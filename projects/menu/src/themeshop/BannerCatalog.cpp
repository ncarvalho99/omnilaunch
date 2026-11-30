#include "themeshop/BannerCatalog.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cctype>
#include <unordered_set>

namespace themeshop::banners {
namespace {
bool validId(const std::string& value) {
    return !value.empty() && value.size() <= 80 &&
        std::all_of(value.begin(), value.end(), [](unsigned char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                   (c >= '0' && c <= '9') || c == '-' || c == '_';
        });
}
bool validColor(const std::string& s) {
    return s.size() == 7 && s[0] == '#' &&
        std::all_of(s.begin() + 1, s.end(), [](unsigned char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        });
}
}

bool approvedImageUrl(const std::string& url) {
    constexpr const char* prefixThemes = "https://themes.nclabs.dev/banners/";
    constexpr const char* prefixBanners = "https://banners.nclabs.dev/banners/";
    const std::string baseThemes(prefixThemes);
    const std::string baseBanners(prefixBanners);
    size_t prefixLen = 0;
    if (url.size() > baseThemes.size() && url.size() <= 512 && url.compare(0, baseThemes.size(), baseThemes) == 0) {
        prefixLen = baseThemes.size();
    } else if (url.size() > baseBanners.size() && url.size() <= 512 && url.compare(0, baseBanners.size(), baseBanners) == 0) {
        prefixLen = baseBanners.size();
    } else {
        return false;
    }
    // Deliberately accept only unescaped path segments: no userinfo, ports,
    // redirects, query tricks, path traversal or fragments are needed here.
    const std::string name = url.substr(prefixLen);
    if (name.size() > 221 || name.find("..") != std::string::npos ||
        name.front() == '.' || name.front() == '-') return false;
    return std::all_of(name.begin(), name.end(), [](unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
               (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
    });
}

bool parse(const std::string& text, Catalog& out, std::string* error) {
    auto fail = [&](const char* message) { if (error) *error = message; return false; };
    if (text.empty() || text.size() > kMaxCatalogBytes) return fail("catalog size");
    try {
        const auto root = nlohmann::json::parse(text);
        if (!root.is_object() || !root.contains("version") || !root["version"].is_number_integer() ||
            root["version"].get<int>() != 1 || !root.contains("banners") || !root["banners"].is_object())
            return fail("catalog shape");
        Catalog parsed;
        parsed.revision = root.value("revision", std::string{});
        parsed.updatedAt = root.value("updated_at", std::string{});
        if (parsed.revision.size() > 128 || parsed.updatedAt.size() > 80) return fail("catalog metadata");
        std::unordered_set<std::string> ids;
        for (const std::string& tab : {std::string("icons"), std::string("music")}) {
            if (!root["banners"].contains(tab) || !root["banners"][tab].is_array() ||
                root["banners"][tab].size() > kMaxItemsPerTab) return fail("category");
            auto& result = parsed.tabs[tab];
            for (const auto& entry : root["banners"][tab]) {
                if (!entry.is_object()) return fail("item shape");
                Item item;
                item.id = entry.value("id", std::string{});
                item.title = entry.value("title", std::string{});
                item.subtitle = entry.value("subtitle", std::string{});
                item.badge = entry.value("badge", std::string("star"));
                item.imageUrl = entry.value("imageUrl", std::string{});
                item.bgStart = entry.value("bgStart", std::string("#001d4a"));
                item.bgEnd = entry.value("bgEnd", std::string("#003882"));
                item.artworkRevision = entry.value("artworkRevision", std::string{});
                item.order = entry.value("order", 1);
                item.active = entry.value("active", true);
                item.textInImage = entry.value("textInImage", false);
                if (!entry.contains("textInImage") && item.id == "music_banner_01" &&
                    (item.imageUrl == "https://themes.nclabs.dev/banners/music_banner_01.png" ||
                     item.imageUrl == "https://banners.nclabs.dev/banners/music_banner_01.png"))
                    item.textInImage = true;
                if (!validId(item.id) || !ids.insert(item.id).second || item.title.empty() ||
                    item.title.size() > 200 || item.subtitle.size() > 400 ||
                    (item.badge != "star" && item.badge != "youtube" && item.badge != "music" && item.badge != "fire") ||
                    !validColor(item.bgStart) || !validColor(item.bgEnd) || item.order < 0 || item.order > 10000 ||
                    item.artworkRevision.size() > 128 || (!item.imageUrl.empty() && !approvedImageUrl(item.imageUrl)))
                    return fail("invalid item");
                if (item.active) result.push_back(std::move(item));
            }
            std::stable_sort(result.begin(), result.end(), [](const Item& a, const Item& b) { return a.order < b.order; });
        }
        out = std::move(parsed);
        if (error) error->clear();
        return true;
    } catch (const std::exception&) {
        return fail("invalid json or type");
    }
}
} // namespace themeshop::banners
