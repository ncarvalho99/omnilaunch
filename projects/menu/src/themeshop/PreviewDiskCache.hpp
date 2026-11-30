#pragma once

#include <cstdint>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

// Catalogue previews (theme covers and sprite sheets, icon pack previews) kept
// on the SD card, so opening the Theme Shop or coming back to a tab reads them
// from the card instead of asking the server again.
//
// All functions touch the SD card: call them from a worker thread.
namespace themeshop::previewcache {

constexpr const char* kDir = "sdmc:/config/OmniLaunch/cache/previews";
// Upper bound for the folder. A full browse of every animated theme (grid
// sheet + fullscreen sheet) is about 80 MB; past this the oldest files go.
constexpr std::uint64_t kMaxBytes = 48ull * 1024 * 1024;

enum class LoadStatus {
    Ok,
    NotFound,
    ExceededLimit,
    Corrupt,
    ReadError
};

struct CacheLoadResult {
    LoadStatus status = LoadStatus::NotFound;
    std::size_t bytesRead = 0;

    constexpr explicit operator bool() const noexcept { return status == LoadStatus::Ok; }
};

// Typed preview cache read: distinguishes missing entries from oversized
// or corrupt ones so callers do not mistakenly re-fetch oversized data.
CacheLoadResult loadResult(const std::string& url, const std::string& token,
                           std::vector<std::uint8_t>& out,
                           std::size_t maxBytes = 0);

// Preserving wrapper: returns true only if status == LoadStatus::Ok.
bool load(const std::string& url, const std::string& token, std::vector<std::uint8_t>& out,
          std::size_t maxBytes = 0);

void store(const std::string& url, const std::string& token, const std::vector<std::uint8_t>& bytes);

// Remove one entry only after its decoded contents proved corrupt.
void discard(const std::string& url, const std::string& token);

// Protect current and candidate banner images from preview-cache eviction while
// a catalog update is staged. A later call replaces the whole protected set.
void protect(const std::vector<std::pair<std::string, std::string>>& entries);

} // namespace themeshop::previewcache
