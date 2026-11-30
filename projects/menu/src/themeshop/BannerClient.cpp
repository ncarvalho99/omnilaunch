#include "BannerClient.hpp"
#include "PreviewDiskCache.hpp"
#include "BannerDiskCache.hpp"
#include "ThemeHttp.hpp"
#include "core/DebugLog.hpp"

#include <nxui/core/ThreadPool.hpp>
#include <nxui/core/Renderer.hpp>
#include <nxui/core/GpuDevice.hpp>
#include <nxui/core/I18n.hpp>
#include <switchu/sd_commit.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <switchu/service_endpoints.hpp>
#ifdef __SWITCH__
#include <switch.h>
#endif

namespace {
constexpr const char* kBannersCatalogUrl = switchu::endpoints::kBannersCatalogUrl;
constexpr const char* kLegacyBannersCatalogUrl = switchu::endpoints::kLegacyBannersCatalogUrl;
constexpr std::size_t kMaxCachedTextures = 8;
constexpr int kMaxImageAttempts = 3;
constexpr std::int64_t kImageRetryGapSeconds = 15;

bool verifyArtworkAddress(const std::string& url, const std::vector<std::uint8_t>& bytes) {
    const auto slash = url.find_last_of('/');
    const auto name = url.substr(slash == std::string::npos ? 0 : slash + 1);
    if (name.size() < 7 + 64 || name.compare(0, 7, "banner_") != 0) return true;
    const std::string digest = name.substr(7, 64);
    if (name.size() != 7 + 64 + 4 ||
        (name.substr(71) != ".png" && name.substr(71) != ".jpg") ||
        digest.find_first_not_of("0123456789abcdef") != std::string::npos) return false;
#ifdef __SWITCH__
    Sha256Context ctx;
    sha256ContextCreate(&ctx);
    sha256ContextUpdate(&ctx, bytes.data(), bytes.size());
    std::uint8_t actual[SHA256_HASH_SIZE];
    sha256ContextGetHash(&ctx, actual);
    static constexpr char hex[] = "0123456789abcdef";
    std::string encoded;
    for (auto b : actual) { encoded.push_back(hex[b >> 4]); encoded.push_back(hex[b & 15]); }
    return encoded == digest;
#else
    // Host builds without libnx do not claim verification for hashed URLs.
    (void)bytes;
    return false;
#endif
}

themeshop::bannercache::Cache& bannerDiskCache() {
    static themeshop::bannercache::Cache cache(
        themeshop::bannercache::kDir,
        [](const std::vector<std::uint8_t>& bytes) {
            return !bytes.empty() && bytes.size() <= themeshop::banners::kMaxImageBytes &&
                   nxui::Texture::decodeMemory(bytes.data(), bytes.size(), 1280).valid();
        },
        [](const std::string& temporary, const std::string& destination) {
            // The caller has written and validated the temporary slot. Commit
            // its bytes before exposing it, then commit the directory rename.
            if (!switchu::commitSdCard("banner image staged")) return false;
            if (std::rename(temporary.c_str(), destination.c_str()) != 0) return false;
            return switchu::commitSdCard("banner image published");
        });
    return cache;
}

themeshop::banners::CatalogTransaction& bannerCatalogTransaction() {
    static themeshop::banners::CatalogTransaction transaction(
        themeshop::banners::kCacheDir,
        [] { return switchu::commitSdCard("banner catalog transaction"); });
    return transaction;
}

std::int64_t monotonicSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

#ifdef SWITCHU_HOMEBREW
constexpr const char* kBundledDir = "romfs:/icons/";
#else
// The sysmodule does not mount ROMFS; the package installs the icons here.
constexpr const char* kBundledDir = "sdmc:/switch/OmniLaunch/icons/";
#endif

// Bundled defaults: localized fallback text and the shipped artwork, used when
// no validated catalog is cached. They never need the network.
void translateBundled(BannerClient::BannerItem& item) {
    auto& i18n = nxui::I18n::instance();
    if (item.id == "icons_banner_01") {
        item.title = i18n.tr("themeshop.banner.icons_title", "Make OmniLaunch truly yours!");
        item.subtitle = i18n.tr("themeshop.banner.icons_subtitle", "Explore and customize with the best icon packs.");
    } else if (item.id == "music_banner_01") {
        item.title = i18n.tr("themeshop.banner.music_title", "Millions of songs at your fingertips!");
        item.subtitle = i18n.tr("themeshop.banner.music_subtitle", "Search, listen and enjoy!");
    }
}

void populateDefaults(std::unordered_map<std::string, std::vector<BannerClient::BannerItem>>& map) {
    BannerClient::BannerItem icons;
    icons.id = "icons_banner_01";
    icons.badge = "star";
    icons.bgStart = "#001d4a";
    icons.bgEnd = "#003882";
    icons.bundled = true;
    icons.artworkRevision = "bundled";
    translateBundled(icons);

    BannerClient::BannerItem music;
    music.id = "music_banner_01";
    music.badge = "youtube";
    music.bgStart = "#13032b";
    music.bgEnd = "#340763";
    // Checked 2026-11-19 against the shipped music banner (1200x190): title,
    // subtitle, logo and carousel dots are part of the image.
    music.textInImage = true;
    music.bundled = true;
    music.artworkRevision = "bundled";
    translateBundled(music);

    map["icons"] = {icons};
    map["music"] = {music};
}
} // namespace

BannerClient& BannerClient::instance() {
    static BannerClient client;
    return client;
}

BannerClient::BannerClient() {
    populateDefaults(m_bannersByTab);
}

std::string BannerClient::imageKey(const BannerItem& item) {
    if (item.bundled)
        return "bundled:" + item.id;
    return item.imageUrl + "|" + item.artworkRevision;
}

std::string BannerClient::bundledPath(const BannerItem& item) const {
    return std::string(kBundledDir) +
           (item.id == "music_banner_01" ? "themeshop_banner_music.png" : "themeshop_banner_icons.png");
}

void BannerClient::setThreadPool(nxui::ThreadPool* pool) {
    m_pool = pool;
    if (!pool || m_isFetching.exchange(true))
        return;
    try {
        pool->submit([this]() {
            try { loadPersisted(); } catch (...) { DebugLog::log("[banners] cache load failed"); }
            m_isFetching.store(false);
        });
    } catch (...) {
        m_isFetching.store(false);
    }
}

void BannerClient::refresh(bool manual) {
    if (!m_pool)
        return;
    const std::int64_t now = monotonicSeconds();
    bool needPersisted = false;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        needPersisted = !m_persistedLoaded;
        if (!needPersisted && !m_policy.shouldFetch(now, manual))
            return;
    }
    if (manual) {
        // A manual refresh gives images that failed their retries another chance.
        std::lock_guard<std::mutex> lk(m_imageMutex);
        for (auto& [key, state] : m_imageCache)
            if (state && state->phase.load() == ImagePhase::Failed)
                state->retryCount.store(0);
    }
    if (m_isFetching.exchange(true))
        return; // one fetch at a time

    try {
    m_pool->submit([this, manual]() {
        try {
            loadPersisted();
            const std::int64_t when = monotonicSeconds();
            bool fetch = false;
            {
                std::lock_guard<std::mutex> lk(m_mutex);
                fetch = m_policy.shouldFetch(when, manual);
            }
            if (fetch)
                fetchRemote();
        } catch (...) {
            DebugLog::log("[banners] refresh aborted");
            std::lock_guard<std::mutex> lk(m_mutex);
            m_policy.onFailure(monotonicSeconds());
        }
        m_isFetching.store(false);
    });
    } catch (...) {
        // A shutting-down pool rejects work; do not leave refresh latched.
        m_isFetching.store(false);
        std::lock_guard<std::mutex> lk(m_mutex);
        m_policy.onFailure(monotonicSeconds());
    }
}

void BannerClient::tick(bool bannerTabVisible) {
    if (bannerTabVisible)
        refresh(false);
}

void BannerClient::loadPersisted() {
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        if (m_persistedLoaded)
            return;
    }
    themeshop::banners::Catalog cached;
    const bool ok = themeshop::banners::loadCatalog(themeshop::banners::kCacheDir, cached);
    if (ok) {
        // Re-pin the last known good assets before any new previews can evict
        // them; the next refresh adds its candidate assets to this set.
        std::vector<std::pair<std::string, std::string>> protectedEntries;
        auto appendArtwork = [](const themeshop::banners::Catalog& catalog,
                                std::vector<std::pair<std::string, std::string>>& entries) {
            for (const auto& [tab, items] : catalog.tabs)
                for (const auto& item : items)
                    if (!item.imageUrl.empty())
                        entries.emplace_back(item.imageUrl, item.artworkRevision.empty()
                            ? (!catalog.revision.empty() ? catalog.revision : catalog.updatedAt)
                            : item.artworkRevision);
        };
        appendArtwork(cached, protectedEntries);
        const auto currentEntries = protectedEntries;
        themeshop::banners::Catalog previous;
        std::vector<std::pair<std::string, std::string>> previousEntries;
        if (themeshop::banners::loadBackupCatalog(themeshop::banners::kCacheDir, previous)) {
            appendArtwork(previous, previousEntries);
            protectedEntries.insert(protectedEntries.end(), previousEntries.begin(), previousEntries.end());
        }
        themeshop::previewcache::protect(protectedEntries); // protect legacy source during migration
        // Current is required; the previous snapshot may be retired under pressure.
        bannerDiskCache().protect(currentEntries, previousEntries);
        // Reclaim interrupted temporaries and abandoned candidates from an earlier run.
        if (!bannerDiskCache().cleanup()) DebugLog::log("[banners] cache cleanup deferred");
        install(std::move(cached));
        std::lock_guard<std::mutex> lk(m_mutex);
        m_previousArtwork = std::move(previousEntries);
    }
    std::lock_guard<std::mutex> lk(m_mutex);
    m_persistedLoaded = true;
    DebugLog::log("[banners] persisted catalog %s", ok ? "loaded" : "absent, using bundled defaults");
}

void BannerClient::protectVisibleArtwork() {
    using Entry = std::pair<std::string, std::string>;
    std::vector<Entry> entries;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        for (const auto& [tab, items] : m_bannersByTab)
            for (const auto& item : items)
                if (!item.bundled && !item.imageUrl.empty())
                    entries.emplace_back(item.imageUrl, item.artworkRevision);
    }
    // protect() also incorporates both snapshots actually on disk. Candidates
    // from a failed publication are no longer pinned by this call.
    themeshop::previewcache::protect(entries); // legacy migration source
    themeshop::bannercache::Cache& cache = bannerDiskCache();
    // Required: the committed catalog on disk (the last known good). Retirable:
    // its recoverable backup and artwork still shown on screen from older tabs.
    std::vector<Entry> required, retirable = entries;
    auto add = [&](const themeshop::banners::Catalog& catalog, std::vector<Entry>& into) {
        for (const auto& [tab, items] : catalog.tabs)
            for (const auto& item : items)
                if (!item.imageUrl.empty())
                    into.emplace_back(item.imageUrl, item.artworkRevision.empty()
                        ? (!catalog.revision.empty() ? catalog.revision : catalog.updatedAt)
                        : item.artworkRevision);
    };
    themeshop::banners::Catalog current, backup;
    // Union with the in-memory persisted set so a transient load failure cannot
    // demote the last known good catalog to retirable.
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        required.insert(required.end(), m_persistedArtwork.begin(), m_persistedArtwork.end());
    }
    if (themeshop::banners::loadCatalog(themeshop::banners::kCacheDir, current)) add(current, required);
    if (themeshop::banners::loadBackupCatalog(themeshop::banners::kCacheDir, backup)) add(backup, retirable);
    cache.protect(required, retirable);
}

bool BannerClient::prepareArtwork(const themeshop::banners::Catalog& catalog) {
    using Entry = std::pair<std::string, std::string>;
    // Required: the committed catalog (last known good) and the candidate being
    // staged. Retirable: the previous recoverable snapshot and artwork that is
    // still visible from an older tab, which may be reclaimed under pressure.
    std::vector<Entry> requiredEntries, retirableEntries;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        requiredEntries = m_persistedArtwork;
        retirableEntries = m_previousArtwork;
        for (const auto& [tab, items] : m_bannersByTab)
            for (const auto& item : items)
                if (!item.bundled && !item.imageUrl.empty())
                    retirableEntries.emplace_back(item.imageUrl, item.artworkRevision);
    }
    for (const auto& [tab, items] : catalog.tabs)
        for (const auto& item : items)
            if (!item.imageUrl.empty())
                requiredEntries.emplace_back(item.imageUrl, item.artworkRevision.empty()
                    ? (!catalog.revision.empty() ? catalog.revision : catalog.updatedAt)
                    : item.artworkRevision);
    std::vector<Entry> protectedEntries = requiredEntries;
    protectedEntries.insert(protectedEntries.end(), retirableEntries.begin(), retirableEntries.end());
    std::sort(protectedEntries.begin(), protectedEntries.end());
    protectedEntries.erase(std::unique(protectedEntries.begin(), protectedEntries.end()), protectedEntries.end());
    themeshop::previewcache::protect(protectedEntries); // protect legacy migration source
    bannerDiskCache().protect(requiredEntries, retirableEntries);

    std::vector<Entry> checked;
    std::size_t totalBytes = 0;
    for (const auto& [tab, items] : catalog.tabs) {
        for (const auto& item : items) {
            if (item.imageUrl.empty())
                continue; // A metadata-only banner is a valid administrative choice.
            const std::string token = item.artworkRevision.empty()
                ? (!catalog.revision.empty() ? catalog.revision : catalog.updatedAt)
                : item.artworkRevision;
            const Entry key{item.imageUrl, token};
            if (std::find(checked.begin(), checked.end(), key) != checked.end())
                continue;
            checked.push_back(key);
            std::vector<std::uint8_t> bytes;
            bool cached = bannerDiskCache().load(item.imageUrl, token, bytes);
            if (!cached && themeshop::previewcache::load(item.imageUrl, token, bytes,
                                                         themeshop::banners::kMaxImageBytes)) {
                // Copy legacy data only after full decode and durable staging;
                // never remove the original on an incomplete migration.
                cached = verifyArtworkAddress(item.imageUrl, bytes) &&
                         bannerDiskCache().store(item.imageUrl, token, bytes);
                if (!cached) bytes.clear(); // bad legacy entry: retry trusted origin
            }
            if (cached) {
                auto decoded = nxui::Texture::decodeMemory(bytes.data(), bytes.size(), 1280);
                if (!decoded.valid()) {
                    // Decode may fail under transient memory pressure. Do not
                    // destroy a previously usable image; retry in a later refresh.
                    return false;
                }
            }
            if (!cached) {
                // Do not overwrite an unreadable protected image: a failed SD
                // read can be transient and its bytes may still be the LKG.
                bytes = themeshop::http::getBytesLimited(item.imageUrl, themeshop::banners::kMaxImageBytes);
                if (bytes.empty() || !verifyArtworkAddress(item.imageUrl, bytes)) return false;
                // Check the remaining candidate budget before decoding or
                // writing the downloaded bytes.
                if (bytes.size() > themeshop::banners::kMaxArtworkBytes - totalBytes)
                    return false;
                const auto decoded = nxui::Texture::decodeMemory(bytes.data(), bytes.size(), 1280);
                if (!decoded.valid()) return false;
                if (!bannerDiskCache().store(item.imageUrl, token, bytes)) return false;
                // Ensure the exact bytes survived persistence, otherwise the
                // catalog cannot be promoted as an offline-capable snapshot.
                std::vector<std::uint8_t> persisted;
                if (!bannerDiskCache().load(item.imageUrl, token, persisted) || persisted != bytes)
                    return false;
            }
            totalBytes += bytes.size();
            if (totalBytes > themeshop::banners::kMaxArtworkBytes)
                return false;
        }
    }
    return switchu::commitSdCard("banner artwork");
}

void BannerClient::install(themeshop::banners::Catalog&& catalog) {
    std::unordered_map<std::string, std::vector<BannerItem>> next;
    for (auto& [tab, items] : catalog.tabs) {
        for (auto& item : items) {
            // Catalogs without per-item revisions fall back to the catalog one,
            // so a republished file under the same URL is a new cache entry.
            if (item.artworkRevision.empty())
                item.artworkRevision = !catalog.revision.empty() ? catalog.revision : catalog.updatedAt;
        }
        next[tab] = std::move(items);
    }
    std::lock_guard<std::mutex> lk(m_mutex);
    m_previousArtwork = std::move(m_persistedArtwork);
    m_persistedArtwork.clear();
    for (const auto& [tab, items] : next)
        for (const auto& item : items)
            if (!item.imageUrl.empty())
                m_persistedArtwork.emplace_back(item.imageUrl, item.artworkRevision);
    // A tab the document defines (even empty) replaces the defaults; the
    // administrator's decision is respected. Missing tabs keep their previous list.
    for (auto& [tab, items] : next) {
        if (items.empty()) {
            // Empty is an explicit administrative decision, not a failed load.
            m_bannersByTab[tab].clear();
            m_pendingByTab.erase(tab);
        } else {
            m_pendingByTab[tab] = std::move(items);
        }
    }
    m_revision = catalog.revision;
    ++m_generation;
}

void BannerClient::fetchRemote() {
    try {
        std::vector<std::uint8_t> bytes;
        try {
            bytes = themeshop::http::getBytesLimited(kBannersCatalogUrl, themeshop::banners::kMaxCatalogBytes);
        } catch (const themeshop::http::Cancelled&) {
            throw;
        } catch (...) {
            bytes = themeshop::http::getBytesLimited(kLegacyBannersCatalogUrl, themeshop::banners::kMaxCatalogBytes);
        }
        const std::string text(bytes.begin(), bytes.end());
        themeshop::banners::Catalog catalog;
        std::string error;
        if (!themeshop::banners::parse(text, catalog, &error)) {
            DebugLog::log("[banners] remote catalog rejected (%s); keeping last good", error.c_str());
            std::lock_guard<std::mutex> lk(m_mutex);
            m_policy.onFailure(monotonicSeconds());
            return;
        }
        bool changed = true;
        {
            std::lock_guard<std::mutex> lk(m_mutex);
            changed = catalog.revision.empty() || catalog.revision != m_revision;
        }
        // Do not promote metadata until every active artwork is decoded and
        // safely available offline. A missing or corrupt image leaves the last
        // usable catalog visible (including its current artwork).
        if (changed && !prepareArtwork(catalog)) {
            protectVisibleArtwork();
            DebugLog::log("[banners] artwork staging failed; keeping last good catalog");
            std::lock_guard<std::mutex> lk(m_mutex);
            m_policy.onFailure(monotonicSeconds());
            return;
        }
        auto& transaction = bannerCatalogTransaction();
        if (transaction.failed() && !transaction.recover()) {
            protectVisibleArtwork();
            std::lock_guard<std::mutex> lk(m_mutex);
            m_policy.onFailure(monotonicSeconds());
            return;
        }
        if (!transaction.save(text, static_cast<std::int64_t>(std::time(nullptr)))) {
            protectVisibleArtwork();
            DebugLog::log("[banners] catalog persistence failed; keeping last good catalog");
            std::lock_guard<std::mutex> lk(m_mutex);
            m_policy.onFailure(monotonicSeconds());
            return;
        }
        if (changed)
            install(std::move(catalog));
        // Drop staged pins after publication; the committed catalog and its
        // actual backup are now recovered from disk by protect().
        protectVisibleArtwork();
        if (!bannerDiskCache().cleanup()) DebugLog::log("[banners] cache cleanup deferred");
        std::lock_guard<std::mutex> lk(m_mutex);
        m_policy.onSuccess(monotonicSeconds());
        DebugLog::log("[banners] catalog refreshed%s", changed ? "" : " (unchanged)");
    } catch (const themeshop::http::Cancelled&) {
        protectVisibleArtwork();
        // Frontend cancellation may be terminal or temporary. A short backoff
        // prevents a visible frame loop from submitting repeated doomed jobs.
        std::lock_guard<std::mutex> lk(m_mutex);
        m_policy.onFailure(monotonicSeconds());
    } catch (const std::exception& e) {
        protectVisibleArtwork();
        DebugLog::log("[banners] fetch failed: %s (keeping last good)", e.what());
        std::lock_guard<std::mutex> lk(m_mutex);
        m_policy.onFailure(monotonicSeconds());
    } catch (...) {
        protectVisibleArtwork();
        throw;
    }
}

std::vector<BannerClient::BannerItem> BannerClient::getBanners(const std::string& tab) const {
    std::lock_guard<std::mutex> lk(m_mutex);
    auto it = m_bannersByTab.find(tab);
    if (it == m_bannersByTab.end())
        return {};
    auto items = it->second; // value snapshot
    // Only bundled defaults follow the console language; authored text is shown
    // exactly as published (single language, no silent override).
    for (auto& item : items)
        if (item.bundled)
            translateBundled(item);
    return items;
}

size_t BannerClient::bannerCount(const std::string& tab) const {
    std::lock_guard<std::mutex> lk(m_mutex);
    auto it = m_bannersByTab.find(tab);
    return it == m_bannersByTab.end() ? 0 : it->second.size();
}

void BannerClient::primeImage(const BannerItem& item) {
    if (!m_pool)
        return;
    if (!item.bundled && (item.imageUrl.empty() || !themeshop::banners::approvedImageUrl(item.imageUrl)))
        return;
    const std::string key = imageKey(item);

    std::shared_ptr<ImageState> state;
    {
        std::lock_guard<std::mutex> lk(m_imageMutex);
        auto& slot = m_imageCache[key];
        if (!slot)
            slot = std::make_shared<ImageState>();
        state = slot;
        state->lastAccessed = ++m_accessCounter;
    }

    ImagePhase phase = state->phase.load();
    if (phase == ImagePhase::Loading || phase == ImagePhase::Downloaded || phase == ImagePhase::Ready)
        return;
    const std::int64_t now = monotonicSeconds();
    if (phase == ImagePhase::Failed) {
        if (state->retryCount.load() >= kMaxImageAttempts)
            return;
        if (now < state->lastAttempt.load() + kImageRetryGapSeconds)
            return;
    }
    if (!state->phase.compare_exchange_strong(phase, ImagePhase::Loading))
        return;
    state->lastAttempt.store(now);
    state->retryCount.fetch_add(1);

    const bool bundled = item.bundled;
    const std::string url = item.imageUrl;
    const std::string token = item.artworkRevision;
    const std::string bundledFile = bundled ? bundledPath(item) : std::string();

    try {
    m_pool->submit([state, bundled, url, token, bundledFile]() {
        nxui::DecodedImage decoded;
        try {
            if (bundled) {
                decoded = nxui::Texture::decodeFile(bundledFile, 1280);
            } else {
                std::vector<std::uint8_t> bytes;
                bool fromCache = bannerDiskCache().load(url, token, bytes);
                if (!fromCache && themeshop::previewcache::load(url, token, bytes, themeshop::banners::kMaxImageBytes)) {
                    // Keep the legacy source intact. A legacy entry that is not
                    // a fully valid image is treated as a miss so a trusted
                    // download can replace it in the dedicated cache.
                    fromCache = verifyArtworkAddress(url, bytes) && bannerDiskCache().store(url, token, bytes);
                    if (!fromCache) bytes.clear();
                }
                if (!fromCache) {
                    bytes = themeshop::http::getBytesLimited(url, themeshop::banners::kMaxImageBytes);
                    if (bytes.empty() || bytes.size() > themeshop::banners::kMaxImageBytes ||
                        !verifyArtworkAddress(url, bytes))
                        bytes.clear();
                }
                if (!bytes.empty()) {
                    decoded = nxui::Texture::decodeMemory(bytes.data(), bytes.size(), 1280);
                    // Only a fully decodable image is kept on the card: an HTML
                    // error page or a truncated download is never cached.
                    if (decoded.valid() && !fromCache)
                        bannerDiskCache().store(url, token, bytes);
                    // Do not delete cached data on a decode failure: memory
                    // pressure can make a valid image temporarily undecodable.
                }
            }
        } catch (...) {
            decoded = nxui::DecodedImage();
        }
        std::lock_guard<std::mutex> lk(state->mutex);
        if (decoded.valid()) {
            state->decoded = std::move(decoded);
            state->phase.store(ImagePhase::Downloaded);
        } else {
            state->phase.store(ImagePhase::Failed);
        }
    });
    } catch (...) {
        state->phase.store(ImagePhase::Failed);
    }
}

const nxui::Texture* BannerClient::bannerTexture(const BannerItem& item) const {
    if (!item.bundled && item.imageUrl.empty())
        return nullptr;
    std::lock_guard<std::mutex> lk(m_imageMutex);
    auto it = m_imageCache.find(imageKey(item));
    if (it == m_imageCache.end() || !it->second)
        return nullptr;
    it->second->lastAccessed = ++const_cast<BannerClient*>(this)->m_accessCounter;
    if (it->second->phase.load() == ImagePhase::Ready) {
        std::lock_guard<std::mutex> innerLk(it->second->mutex);
        if (it->second->texture.valid())
            return &it->second->texture;
    }
    return nullptr;
}

bool BannerClient::imageSettled(const BannerItem& item) const {
    if (!item.bundled && item.imageUrl.empty())
        return true; // nothing to wait for
    std::lock_guard<std::mutex> lk(m_imageMutex);
    auto it = m_imageCache.find(imageKey(item));
    if (it == m_imageCache.end() || !it->second)
        return false;
    const ImagePhase phase = it->second->phase.load();
    return phase == ImagePhase::Ready ||
           (phase == ImagePhase::Failed && it->second->retryCount.load() >= kMaxImageAttempts);
}

void BannerClient::promoteReadyCatalog() {
    std::vector<std::pair<std::string, BannerItem>> pending;
    std::uint64_t generation = 0;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        generation = m_generation;
        for (const auto& [tab, items] : m_pendingByTab)
            if (!items.empty()) pending.emplace_back(tab, items.front());
    }
    for (const auto& [tab, first] : pending) {
        primeImage(first);
        // A permanent failure does not replace a currently visible composition
        // with an empty rectangle. A metadata-only banner is immediately ready.
        if ((first.bundled || !first.imageUrl.empty()) && !bannerTexture(first))
            continue;
        std::lock_guard<std::mutex> lk(m_mutex);
        auto it = m_pendingByTab.find(tab);
        if (generation == m_generation && it != m_pendingByTab.end() && !it->second.empty() &&
            imageKey(it->second.front()) == imageKey(first)) {
            m_bannersByTab[tab] = std::move(it->second);
            m_pendingByTab.erase(it);
        }
    }
}

void BannerClient::updateTextures() {
    if (!m_gpu || !m_renderer)
        return;

    {
    std::lock_guard<std::mutex> lk(m_imageMutex);
    for (auto& [key, state] : m_imageCache) {
        if (!state || state->phase.load() != ImagePhase::Downloaded)
            continue;
        std::lock_guard<std::mutex> innerLk(state->mutex);
        nxui::Texture tex;
        const bool ok = state->decoded.valid() &&
                        tex.loadFromDecoded(*m_gpu, *m_renderer, state->decoded);
        state->decoded = nxui::DecodedImage();
        if (ok) {
            state->texture = std::move(tex);
            state->phase.store(ImagePhase::Ready);
        } else {
            state->phase.store(ImagePhase::Failed);
        }
    }

    // Bounded GPU memory; textures are destroyed here, on the render thread.
    // Entries for artwork no catalog refers to any more age out the same way.
    while (m_imageCache.size() > kMaxCachedTextures) {
        std::string oldest;
        std::uint64_t oldestAccess = UINT64_MAX;
        for (const auto& [key, state] : m_imageCache) {
            if (state && state->phase.load() != ImagePhase::Loading && state->lastAccessed < oldestAccess) {
                oldestAccess = state->lastAccessed;
                oldest = key;
            }
        }
        if (oldest.empty())
            break;
        m_imageCache.erase(oldest);
    }
    } // m_imageMutex; promotion calls the image API and takes this lock again.
    promoteReadyCatalog();
}
