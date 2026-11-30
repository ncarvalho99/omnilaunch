#pragma once

#include "themeshop/BannerCatalog.hpp"

#include <cstdint>
#include <functional>
#include <string>

// Persistence and refresh policy for the banner catalog. Pure C++ (no GPU,
// network or libnx) so offline cases run as host tests. Artwork is stored by
// the dedicated BannerDiskCache; legacy preview entries are migration sources.
namespace themeshop::banners {

constexpr const char* kCacheDir = "sdmc:/config/OmniLaunch/cache/banners";

// Last validated catalog: catalog.json, with catalog.json.bak holding the one
// before it and meta.json the wall-clock time of the last successful fetch.
// save() keeps the previous good file until the new one is fully written.
bool saveCatalog(const std::string& dir, const std::string& rawJson, std::int64_t fetchedAtUnix);
// A single serialized owner must use this instead of saveCatalog when a
// filesystem commit is required. A failed commit latches until recover() succeeds.
// Never mix transactional and legacy saves for the same directory.
class CatalogTransaction {
public:
    using Commit = std::function<bool()>;
    CatalogTransaction(std::string dir, Commit commit);
    bool save(const std::string& rawJson, std::int64_t fetchedAtUnix);
    bool recover();
    bool failed() const { return m_failed; }
private:
    std::string m_dir;
    Commit m_commit;
    bool m_failed = false;
};

// Tries the pending recovery snapshot, catalog.json, then catalog.json.bak; only a document that passes
// parse() is returned, so a truncated or hand-edited file is never trusted.
bool loadCatalog(const std::string& dir, Catalog& out, std::int64_t* fetchedAtUnix = nullptr);
// Inspect the previous snapshot separately so its image cache keys can be
// protected before a later pruning pass (offline recovery after interruption).
bool loadBackupCatalog(const std::string& dir, Catalog& out);

// Refresh scheduling in monotonic seconds. Caller serializes concurrent
// fetches; this only decides when a new one is allowed.
class RefreshPolicy {
public:
    static constexpr std::int64_t kTtlSeconds = 600;        // visible-tab refresh
    static constexpr std::int64_t kBackoffStartSeconds = 30;
    static constexpr std::int64_t kBackoffMaxSeconds = 600;
    static constexpr std::int64_t kManualMinGapSeconds = 5;  // anti-hammering

    bool shouldFetch(std::int64_t now, bool manual) const;
    void onSuccess(std::int64_t now);
    void onFailure(std::int64_t now);
    int consecutiveFailures() const { return m_failures; }

private:
    bool m_everFetched = false;
    bool m_everAttempted = false;
    std::int64_t m_lastSuccess = 0;
    std::int64_t m_lastAttempt = 0;
    std::int64_t m_nextAllowed = 0;
    int m_failures = 0;
};

} // namespace themeshop::banners
