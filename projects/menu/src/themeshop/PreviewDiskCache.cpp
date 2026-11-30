#include "PreviewDiskCache.hpp"
#include "BannerStore.hpp"

#include "core/DebugLog.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <unordered_set>

namespace themeshop::previewcache {

// The runtime admission check below accounts for actual disk usage. A static
// catalog-count assertion cannot bound mixed visible snapshots or legacy data.

namespace {

std::mutex g_writeMutex; // one writer / pruner at a time
std::uint64_t g_approxTotalBytes = 0;
bool g_sizeInitialized = false;
int g_storesSincePrune = 0;
std::unordered_set<std::string> g_protectedPaths;
bool g_bannerProtectionInitialized = false;

std::string fileFor(const std::string& url, const std::string& token) {
    // FNV-1a 64: a stable name, not a security boundary.
    std::uint64_t h = 1469598103934665603ull;
    auto mix = [&](const std::string& s) {
        for (unsigned char c : s) {
            h ^= c;
            h *= 1099511628211ull;
        }
    };
    mix(url);
    mix("|");
    mix(token);
    char name[32];
    std::snprintf(name, sizeof(name), "%016llx.img", (unsigned long long)h);
    return std::string(kDir) + "/" + name;
}

// Called under g_writeMutex, before the first prune can evict a persisted
// banner. No HTTP/GPU access and no call back into previewcache.
void ensureBannerProtectionLocked() {
    if (g_bannerProtectionInitialized)
        return;
    g_bannerProtectionInitialized = true;
    auto addCatalog = [](const themeshop::banners::Catalog& catalog) {
        for (const auto& [tab, items] : catalog.tabs)
            for (const auto& item : items)
                if (!item.imageUrl.empty()) {
                    const auto& token = !item.artworkRevision.empty() ? item.artworkRevision :
                        (!catalog.revision.empty() ? catalog.revision : catalog.updatedAt);
                    g_protectedPaths.insert(fileFor(item.imageUrl, token));
                }
    };
    themeshop::banners::Catalog current, previous;
    if (themeshop::banners::loadCatalog(themeshop::banners::kCacheDir, current))
        addCatalog(current);
    if (themeshop::banners::loadBackupCatalog(themeshop::banners::kCacheDir, previous))
        addCatalog(previous);
}

// A preview is a JPEG, PNG or WebP; anything else (an error page) is refused.
bool looksLikeImage(const std::vector<std::uint8_t>& b) {
    if (b.size() < 12)
        return false;
    if (b[0] == 0xFF && b[1] == 0xD8)
        return true; // JPEG
    if (b[0] == 0x89 && b[1] == 'P' && b[2] == 'N' && b[3] == 'G')
        return true;
    return b[0] == 'R' && b[1] == 'I' && b[2] == 'F' && b[3] == 'F' && b[8] == 'W' && b[9] == 'E';
}

// Make room before creating a temporary file. Protected legacy catalog assets
// may already exceed the nominal budget; preserve them and refuse new writes.
void prune(std::uint64_t target = kMaxBytes * 3 / 4) {
    namespace fs = std::filesystem;
    struct Item { fs::path path; std::uint64_t size; fs::file_time_type time; };
    std::vector<Item> items;
    std::uint64_t total = 0;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(kDir, ec)) {
        if (ec)
            break;
        std::error_code fe;
        const bool regular = e.is_regular_file(fe);
        if (fe) { total = UINT64_MAX; break; }
        if (!regular)
            continue;
        // prune() runs under g_writeMutex after the current write finished, so
        // any ".tmp" here is the leftover of an interrupted write.
        if (e.path().extension() == ".tmp") {
            std::error_code te;
            if (fs::remove(e.path(), te))
                continue;
            // Failed cleanup still occupies space and must be accounted for.
        }
        const auto size = e.file_size(fe);
        if (fe) { total = UINT64_MAX; break; } // fail closed on an unreadable size
        const auto time = e.last_write_time(fe);
        if (fe) { total = UINT64_MAX; break; }
        Item it{e.path(), static_cast<std::uint64_t>(size), time};
        if (it.size > UINT64_MAX - total) { total = UINT64_MAX; break; }
        total += it.size;
        items.push_back(std::move(it));
    }
    if (ec || total == UINT64_MAX) {
        DebugLog::log("[preview-cache] scan failed; refusing cache write until a successful rescan");
        g_approxTotalBytes = UINT64_MAX; // failed scan: do not evict or admit writes
        g_sizeInitialized = false;
        return;
    }
    g_approxTotalBytes = total;
    g_sizeInitialized = true;
    g_storesSincePrune = 0;

    if (total <= target)
        return;
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.time < b.time; });
    int removed = 0;
    for (const auto& it : items) {
        if (total <= target)
            break;
        if (g_protectedPaths.count(it.path.string()) != 0)
            continue;
        std::error_code re;
        if (fs::remove(it.path, re)) {
            total -= it.size;
            ++removed;
        }
    }
    g_approxTotalBytes = total;
    DebugLog::log("[preview-cache] pruned %d file(s), %.1f MB left", removed, total / 1048576.0);
}

} // namespace

CacheLoadResult loadResult(const std::string& url, const std::string& token,
                           std::vector<std::uint8_t>& out,
                           std::size_t maxBytes) {
    std::lock_guard<std::mutex> lk(g_writeMutex);
    const std::string path = fileFor(url, token);
    std::error_code ec;
    const auto fileSize = std::filesystem::file_size(path, ec);
    if (!ec && maxBytes > 0 && fileSize > maxBytes) {
        return CacheLoadResult{LoadStatus::ExceededLimit, static_cast<std::size_t>(fileSize)};
    }

    FILE* rawFile = std::fopen(path.c_str(), "rb");
    if (!rawFile) {
        return CacheLoadResult{LoadStatus::NotFound, 0};
    }
    std::unique_ptr<FILE, decltype(&std::fclose)> f(rawFile, &std::fclose);

    std::vector<std::uint8_t> bytes;
    std::uint8_t buf[16384];
    std::size_t n;
    bool oversized = false;
    while ((n = std::fread(buf, 1, sizeof(buf), f.get())) > 0) {
        if (maxBytes && (bytes.size() > maxBytes || n > maxBytes - bytes.size())) {
            oversized = true;
            break;
        }
        bytes.insert(bytes.end(), buf, buf + n);
    }
    const bool readError = std::ferror(f.get()) != 0;
    if (oversized) {
        return CacheLoadResult{LoadStatus::ExceededLimit, bytes.size()};
    }
    if (readError) {
        return CacheLoadResult{LoadStatus::ReadError, bytes.size()};
    }
    if (!looksLikeImage(bytes)) {
        // A transient read error or partial SD access is not proof that the
        // existing file is corrupt. Only an explicit decoded failure may
        // discard it; never delete it from this shared read path.
        return CacheLoadResult{LoadStatus::Corrupt, bytes.size()};
    }
    const std::size_t total = bytes.size();
    out = std::move(bytes);
    return CacheLoadResult{LoadStatus::Ok, total};
}

bool load(const std::string& url, const std::string& token, std::vector<std::uint8_t>& out,
          std::size_t maxBytes) {
    return loadResult(url, token, out, maxBytes).status == LoadStatus::Ok;
}

void protect(const std::vector<std::pair<std::string, std::string>>& entries) {
    std::lock_guard<std::mutex> lk(g_writeMutex);
    ensureBannerProtectionLocked();
    g_protectedPaths.clear();
    // The in-memory previous snapshot can differ from catalog.json.bak after
    // an unchanged save or corrupt-primary recovery. Always include the actual
    // disk snapshots before adding the caller's visible/candidate entries.
    g_bannerProtectionInitialized = false;
    ensureBannerProtectionLocked();
    for (const auto& [url, token] : entries)
        g_protectedPaths.insert(fileFor(url, token));
}

void discard(const std::string& url, const std::string& token) {
    std::lock_guard<std::mutex> lk(g_writeMutex);
    const std::string path = fileFor(url, token);
    std::remove(path.c_str());
    // Recalculate lazily; subtraction is unreliable if another process or a
    // prior partial write changed the file size.
    g_sizeInitialized = false;
}

void store(const std::string& url, const std::string& token, const std::vector<std::uint8_t>& bytes) {
    if (!looksLikeImage(bytes))
        return;
    std::lock_guard<std::mutex> lk(g_writeMutex);
    ensureBannerProtectionLocked();
    std::error_code ec;
    std::filesystem::create_directories(kDir, ec);
    const std::string path = fileFor(url, token);
    const std::string tmp = path + ".tmp";
    // Count existing files (including protected legacy entries) and reserve the
    // entire temporary write. Never delete protected data merely to meet a cap.
    // If they alone exceed the cap, refuse new cache writes until space is freed.
    if (bytes.size() > kMaxBytes) return;
    prune(kMaxBytes - bytes.size());
    if (g_approxTotalBytes > kMaxBytes - bytes.size()) {
        DebugLog::log("[preview-cache] insufficient cache budget; preserving protected entries");
        return;
    }
    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f)
        return;
    bool ok = std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size() &&
              std::fflush(f) == 0;
    if (std::fclose(f) != 0)
        ok = false;
    if (!ok) {
        std::remove(tmp.c_str());
        return;
    }
    // On FAT replacement requires removing the destination. Protected banner
    // snapshots must never lose the old bytes if a write is interrupted; their
    // content identity is immutable, so existing entries are left untouched.
    if (g_protectedPaths.count(path) && std::filesystem::exists(path, ec)) {
        std::vector<std::uint8_t> existing;
        if (FILE* old = std::fopen(path.c_str(), "rb")) {
            std::uint8_t chunk[16384];
            std::size_t got;
            while ((got = std::fread(chunk, 1, sizeof(chunk), old)) > 0 &&
                   existing.size() <= bytes.size())
                existing.insert(existing.end(), chunk, chunk + got);
            std::fclose(old);
        }
        if (existing == bytes) {
            std::remove(tmp.c_str());
            return; // identical immutable asset; avoid an unnecessary rewrite
        }
        // Different bytes may indicate corruption or a transient read error;
        // preserve them until a crash-safe repair transaction is available.
    }
    // On FAT, a destination cannot be replaced atomically. Keep the existing
    // protected entry (even if unreadable) rather than creating a crash window
    // where the last-known-good asset is lost. An explicit repair transaction
    // is needed to replace it safely.
    if (g_protectedPaths.count(path) && std::filesystem::exists(path, ec)) {
        std::remove(tmp.c_str());
        return;
    }
    std::remove(path.c_str());
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        std::remove(tmp.c_str());
        return;
    }
    g_approxTotalBytes += bytes.size();
    ++g_storesSincePrune;
    if (!g_sizeInitialized || g_approxTotalBytes > kMaxBytes || g_storesSincePrune >= 20) {
        prune();
    }
}

} // namespace themeshop::previewcache
