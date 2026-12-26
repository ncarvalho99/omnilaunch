#include "SteamGridDbManager.hpp"
#include <mutex>
#include <unordered_set>
#include "ArtworkCache.hpp"

#include "core/DebugLog.hpp"

#include <nxui/core/ImageDecode.hpp>
#include <nxui/third_party/stb/stb_image.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <system_error>

namespace {

constexpr std::uint32_t kArtworkCacheMagic = 0x43415553; // "SUAC"
constexpr std::uint32_t kArtworkCacheVersion = 1;

struct ArtworkCacheHeader {
    std::uint32_t magic = kArtworkCacheMagic;
    std::uint32_t version = kArtworkCacheVersion;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint64_t sourceSize = 0;
    std::int64_t sourceWriteTime = 0;
    std::uint64_t payloadSize = 0;
};
static_assert(sizeof(ArtworkCacheHeader) == 40);

struct SourceStamp {
    std::uint64_t size = 0;
    std::int64_t writeTime = 0;
    bool valid = false;
};

SourceStamp sourceStamp(const std::string& path) {
    std::error_code ec;
    SourceStamp stamp;
    stamp.size = std::filesystem::file_size(path, ec);
    if (ec) return stamp;
    const auto writeTime = std::filesystem::last_write_time(path, ec);
    if (ec) return stamp;
    stamp.writeTime = static_cast<std::int64_t>(writeTime.time_since_epoch().count());
    stamp.valid = true;
    return stamp;
}

std::mutex s_refusedMutex;
std::unordered_set<std::string> s_refusedSources;

// Every staging owns its temporary. Two decodes of the same
// source and dimensions can run at once -- the recent-widget job and the Metro
// job both decode a 640x360 hero -- and a fixed `<cache>.tmp` let one publish or
// remove the other's bytes. The sequence is process-wide; the final cache path
// and its format are unchanged.
std::atomic<std::uint64_t> s_stagingSequence{0};

void recordRefusal(const std::string& stampKey) {
    std::lock_guard<std::mutex> lk(s_refusedMutex);
    if (s_refusedSources.size() >= 512) {
        s_refusedSources.clear();
    }
    s_refusedSources.insert(stampKey);
}

std::string cachePathFor(const std::string& source, int width, int height) {
    return source + "." + std::to_string(width) + "x" + std::to_string(height)
        + ".rgba-cache";
}

bool load(const std::string& source, int width, int height,
          std::vector<std::uint8_t>& rgba) {
    const SourceStamp stamp = sourceStamp(source);
    if (!stamp.valid) return false;
    const std::string cachePath = cachePathFor(source, width, height);
    const auto started = std::chrono::steady_clock::now();
    std::ifstream input(cachePath, std::ios::binary);
    if (!input) return false;

    ArtworkCacheHeader header{};
    input.read(reinterpret_cast<char*>(&header), sizeof(header));
    const std::uint64_t expected = static_cast<std::uint64_t>(width)
                                 * static_cast<std::uint64_t>(height) * 4ULL;
    if (!input || header.magic != kArtworkCacheMagic
        || header.version != kArtworkCacheVersion
        || header.width != static_cast<std::uint32_t>(width)
        || header.height != static_cast<std::uint32_t>(height)
        || header.sourceSize != stamp.size
        || header.sourceWriteTime != stamp.writeTime
        || header.payloadSize != expected) {
        return false;
    }

    rgba.resize(static_cast<std::size_t>(expected));
    input.read(reinterpret_cast<char*>(rgba.data()), static_cast<std::streamsize>(expected));
    if (!input) {
        rgba.clear();
        return false;
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started).count();
    DebugLog::log("[steamgriddb-ui] raw cache hit path=%s bytes=%llu read=%ldms",
                  cachePath.c_str(), static_cast<unsigned long long>(expected), elapsed);
    return true;
}

bool sameIdentity(const SourceStamp& a, const SourceStamp& b) {
    return a.valid && b.valid && a.size == b.size && a.writeTime == b.writeTime;
}

// Writes the sidecar under `<cache>.tmp.<sequence>` with the identity the pixels
// were read from. Nothing is visible at the cache path until publishSidecar()
// re-validates that identity and renames it.
bool stageSidecar(const std::string& source, int width, int height,
                  const std::vector<std::uint8_t>& rgba, const SourceStamp& readStamp,
                  std::string& temporaryPath) {
    const std::uint64_t expected = static_cast<std::uint64_t>(width)
                                 * static_cast<std::uint64_t>(height) * 4ULL;
    if (!readStamp.valid || rgba.size() != expected) return false;

    ArtworkCacheHeader header;
    header.width = static_cast<std::uint32_t>(width);
    header.height = static_cast<std::uint32_t>(height);
    header.sourceSize = readStamp.size;
    header.sourceWriteTime = readStamp.writeTime;
    header.payloadSize = expected;

    const std::string cachePath = cachePathFor(source, width, height);
    // One temporary per staging. A refusal or failure removes only this path, so
    // a concurrent job's staged bytes are never touched.
    temporaryPath = cachePath + ".tmp." +
                    std::to_string(s_stagingSequence.fetch_add(1, std::memory_order_relaxed) + 1);
    std::ofstream output(temporaryPath, std::ios::binary | std::ios::trunc);
    if (!output) return false;
    output.write(reinterpret_cast<const char*>(&header), sizeof(header));
    output.write(reinterpret_cast<const char*>(rgba.data()),
                 static_cast<std::streamsize>(rgba.size()));
    output.close();
    if (!output) {
        std::error_code cleanupEc;
        std::filesystem::remove(temporaryPath, cleanupEc);
        temporaryPath.clear();
        return false;
    }
    return true;
}

struct SidecarPublishReport {
    std::string cachePath;
    std::uint64_t expectedBytes = 0;
    long elapsedMs = 0;
    bool completed = false;
};

// Publishes a staged sidecar only while the source still has the identity it was
// read from. The caller holds the artwork-replacement synchronization around
// this call, so the check and the rename cannot be split by a replacement. The
// function does no logging: telemetry runs after the caller's commit section
// returns, so a UI cancel waiting for the job mutex never waits on FileLog.
bool publishSidecar(const std::string& source, int width, int height,
                    const SourceStamp& readStamp, const std::string& temporaryPath,
                    SidecarPublishReport* report) {
    std::error_code ec;
    if (temporaryPath.empty()) return false;
    if (!sameIdentity(sourceStamp(source), readStamp)) {
        std::filesystem::remove(temporaryPath, ec);
        return false;
    }
    const std::string cachePath = cachePathFor(source, width, height);
    const auto started = std::chrono::steady_clock::now();
    std::filesystem::remove(cachePath, ec);
    ec.clear();
    std::filesystem::rename(temporaryPath, cachePath, ec);
    if (ec) {
        std::filesystem::remove(temporaryPath, ec);
        return false;
    }
    const std::uint64_t expected = static_cast<std::uint64_t>(width)
                                 * static_cast<std::uint64_t>(height) * 4ULL;
    if (report) {
        report->cachePath = cachePath;
        report->expectedBytes = expected;
        report->elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started).count();
        report->completed = true;
    }
    return true;
}

// Stages, validates and publishes the sidecar for pixels that were read from
// `readStamp`. With no commit section the identity is still re-validated at
// publish time, so stale pixels can never be stamped with a newer source.
void commitSidecar(const std::string& source, int width, int height,
                   const std::vector<std::uint8_t>& rgba, const SourceStamp& readStamp,
                   const steamgriddb::artwork::CommitSection& commitSection) {
    std::string temporaryPath;
    if (!stageSidecar(source, width, height, rgba, readStamp, temporaryPath)) return;
    SidecarPublishReport report;
    const steamgriddb::artwork::PublishAction publish = [&]() {
        return publishSidecar(source, width, height, readStamp, temporaryPath, &report);
    };
    const bool published = commitSection ? commitSection(publish) : publish();
    if (!published) {
        std::error_code ec;
        std::filesystem::remove(temporaryPath, ec);
    }
    // The commit section (TitleGuard plus the job mutex) has returned, so this
    // telemetry is outside both locks. FileLog may flush and commit the card; a
    // cancellation awaiting the job mutex must not wait for it.
    if (report.completed) {
        DebugLog::log("[steamgriddb-ui] raw cache saved path=%s bytes=%llu write=%ldms",
                      report.cachePath.c_str(), static_cast<unsigned long long>(report.expectedBytes),
                      report.elapsedMs);
    }
}

} // namespace

namespace steamgriddb::artwork {

DecodedImage decode(const std::string& source, int outputWidth, int outputHeight,
                    bool fill, const CommitSection& commitSection) {
    DecodedImage out;
    out.width = std::max(1, outputWidth);
    out.height = std::max(1, outputHeight);
    if (load(source, out.width, out.height, out.rgba)) return out;

    const SourceStamp stamp = sourceStamp(source);
    const std::string stampKey = source + ":" + std::to_string(stamp.size) + ":" + std::to_string(stamp.writeTime);

    {
        std::lock_guard<std::mutex> lk(s_refusedMutex);
        if (s_refusedSources.find(stampKey) != s_refusedSources.end()) {
            return out;
        }
    }

    const auto probeStatus = SteamGridDbManager::probeArtwork(source, SteamGridDbManager::ArtworkKind::None);
    if (probeStatus == SteamGridDbManager::ArtworkStatus::Invalid) {
        recordRefusal(stampKey);
        // Cache reader is non-destructive: do NOT unlink files asynchronously from background decode threads.
        // File repair/deletion is strictly coordinated by TitleGuard under authoritative transaction paths.
        DebugLog::log("[steamgriddb-ui] confirmed invalid image path=%s (refused, non-destructive)", source.c_str());
        return out;
    }
    if (probeStatus == SteamGridDbManager::ArtworkStatus::Deferred) {
        // Do NOT permanently cache refusal for transient Deferred probe (e.g. transient I/O or memory pressure)
        DebugLog::log("[steamgriddb-ui] image probe deferred path=%s (preserved)", source.c_str());
        return out;
    }
    if (probeStatus == SteamGridDbManager::ArtworkStatus::Missing) {
        recordRefusal(stampKey);
        return out;
    }

    const auto loadStarted = std::chrono::steady_clock::now();
    int width = 0, height = 0, channels = 0;
    // The identity the pixels are read from. The sidecar is published only if the
    // source still has this identity after the read: re-reading the pathname at
    // save time (the old protocol) could stamp pixels from the previous scrape
    // with the replacement's identity, and the requeued decode accepted them.
    const SourceStamp readStamp = sourceStamp(source);
    // Size first: stb_image decodes at full size before the scaling below, and a
    // 3840x1240 hero is 19 MB at once. Over 3840x2160 is refused, and big ones
    // decode one at a time (nxui/core/ImageDecode.hpp, from HomeNX 8a86099).
    if (!stbi_info(source.c_str(), &width, &height, &channels) ||
        !nxui::image::sizeAllowed(width, height, source.c_str())) {
        recordRefusal(stampKey);
        DebugLog::log("[steamgriddb-ui] image refused path=%s source=%dx%d", source.c_str(), width, height);
        return out;
    }
    nxui::image::BigDecode one(width, height); // until scaled below
    stbi_uc* raw = stbi_load(source.c_str(), &width, &height, &channels, 4);
    if (!raw || width <= 0 || height <= 0) {
        if (raw) stbi_image_free(raw);
        recordRefusal(stampKey);
        return out;
    }
    const auto loadedAt = std::chrono::steady_clock::now();

    if (width == out.width && height == out.height) {
        out.rgba.assign(raw, raw + static_cast<std::size_t>(width) * height * 4);
        stbi_image_free(raw);
        commitSidecar(source, out.width, out.height, out.rgba, readStamp, commitSection);
        DebugLog::log("[steamgriddb-ui] image path=%s source=%dx%d load=%ldms scale=0ms",
                      source.c_str(), width, height,
                      std::chrono::duration_cast<std::chrono::milliseconds>(
                          loadedAt - loadStarted).count());
        return out;
    }

    out.rgba.assign(static_cast<std::size_t>(out.width) * out.height * 4, 0);
    const float scaleX = static_cast<float>(out.width) / width;
    const float scaleY = static_cast<float>(out.height) / height;
    const float scale = fill ? std::max(scaleX, scaleY) : std::min(scaleX, scaleY);
    const float drawnWidth = width * scale;
    const float drawnHeight = height * scale;
    const float offsetX = (out.width - drawnWidth) * 0.5f;
    const float offsetY = (out.height - drawnHeight) * 0.5f;
    const float inverseScale = 1.f / scale;

    std::vector<int> sourceXs(static_cast<std::size_t>(out.width), -1);
    std::vector<int> sourceYs(static_cast<std::size_t>(out.height), -1);
    for (int x = 0; x < out.width; ++x) {
        const float pixel = (x - offsetX) * inverseScale;
        if (fill || (pixel >= 0.f && pixel < width))
            sourceXs[static_cast<std::size_t>(x)] =
                std::clamp(static_cast<int>(pixel), 0, width - 1);
    }
    for (int y = 0; y < out.height; ++y) {
        const float pixel = (y - offsetY) * inverseScale;
        if (fill || (pixel >= 0.f && pixel < height))
            sourceYs[static_cast<std::size_t>(y)] =
                std::clamp(static_cast<int>(pixel), 0, height - 1);
    }

    const auto* sourcePixels = reinterpret_cast<const std::uint32_t*>(raw);
    auto* destinationPixels = reinterpret_cast<std::uint32_t*>(out.rgba.data());
    for (int y = 0; y < out.height; ++y) {
        const int sourceY = sourceYs[static_cast<std::size_t>(y)];
        if (sourceY < 0) continue;
        auto* destinationRow = destinationPixels + static_cast<std::size_t>(y) * out.width;
        const auto* sourceRow = sourcePixels + static_cast<std::size_t>(sourceY) * width;
        for (int x = 0; x < out.width; ++x) {
            const int sourceX = sourceXs[static_cast<std::size_t>(x)];
            if (sourceX >= 0) destinationRow[x] = sourceRow[sourceX];
        }
    }
    const auto scaledAt = std::chrono::steady_clock::now();
    stbi_image_free(raw);
    commitSidecar(source, out.width, out.height, out.rgba, readStamp, commitSection);
    DebugLog::log("[steamgriddb-ui] image path=%s source=%dx%d load=%ldms scale=%ldms",
                  source.c_str(), width, height,
                  std::chrono::duration_cast<std::chrono::milliseconds>(
                      loadedAt - loadStarted).count(),
                  std::chrono::duration_cast<std::chrono::milliseconds>(
                      scaledAt - loadedAt).count());
    return out;
}

bool prepare(const std::string& source, int outputWidth, int outputHeight, bool fill) {
    return !decode(source, outputWidth, outputHeight, fill).rgba.empty();
}

void remove(const std::string& source, int outputWidth, int outputHeight) {
    std::error_code ec;
    std::filesystem::remove(cachePathFor(source, outputWidth, outputHeight), ec);
    clearRefused(source);
}

void clearRefused(const std::string& source) {
    std::lock_guard<std::mutex> lk(s_refusedMutex);
    if (source.empty()) {
        s_refusedSources.clear();
    } else {
        const std::string prefix = source + ":";
        for (auto it = s_refusedSources.begin(); it != s_refusedSources.end(); ) {
            if (*it == source || it->rfind(prefix, 0) == 0) {
                it = s_refusedSources.erase(it);
            } else {
                ++it;
            }
        }
    }
}

} // namespace steamgriddb::artwork
