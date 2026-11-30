#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

// Pure banner catalog validation: no network, filesystem, GPU, or localization.
// Remote image paths are never interpreted as local files.
namespace themeshop::banners {
constexpr std::size_t kMaxCatalogBytes = 256 * 1024;
constexpr std::size_t kMaxItemsPerTab = 24;
constexpr std::size_t kMaxImageBytes = 4 * 1024 * 1024; // server: MAX_IMAGE_BYTES
// Aggregate size of active artwork admitted from one remote catalog. The
// server enforces the same nominal figure. Runtime cache admission must also
// account for legacy files and multiple separately visible catalog snapshots.
constexpr std::size_t kMaxArtworkBytes = 6 * 1024 * 1024;

struct Item {
    std::string id;
    std::string title;
    std::string subtitle;
    std::string badge = "star";
    std::string imageUrl;
    std::string bgStart = "#001d4a";
    std::string bgEnd = "#003882";
    std::string artworkRevision;
    int order = 1;
    bool active = true;
    bool textInImage = false;
    // Set only by populateDefaults(), never by a downloaded document.
    bool bundled = false;
};
struct Catalog {
    std::string revision;
    std::string updatedAt;
    std::unordered_map<std::string, std::vector<Item>> tabs;
};

bool approvedImageUrl(const std::string& url);
// On failure out is unchanged. Known legacy catalogs without revision or
// textInImage are accepted, preserving their original music composition only
// for the exact historical asset URL; a republished item can explicitly set it.
bool parse(const std::string& json, Catalog& out, std::string* error = nullptr);
} // namespace themeshop::banners
