#pragma once

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <string>

namespace switchu::endpoints {

// Canonical public hostnames
inline constexpr const char* kThemesHost = "themes.nclabs.dev";
inline constexpr const char* kIconsHost = "icons.nclabs.dev";
inline constexpr const char* kBannersHost = "banners.nclabs.dev";
inline constexpr const char* kSpeedtestHost = "speedtest.nclabs.dev";
inline constexpr const char* kGalleryHost = "gallery.nclabs.dev";
inline constexpr const char* kMetadataHost = "metadata.nclabs.dev";
inline constexpr const char* kYtdlHost = "ytdl.nclabs.dev";

// Administrative hostname (never forwarded console credentials)
inline constexpr const char* kAdminHost = "admin.nclabs.dev";
inline constexpr const char* kStatusHost = "status.nclabs.dev";

// Legacy compatibility hostnames
inline constexpr const char* kLegacyApiHost = "switchu-api.nclabs.dev";
inline constexpr const char* kOmniLaunchApiHost = "omnilaunch-api.nclabs.dev";

// Base URLs (HTTPS only)
inline constexpr const char* kThemesBaseUrl = "https://themes.nclabs.dev";
inline constexpr const char* kIconsBaseUrl = "https://icons.nclabs.dev";
inline constexpr const char* kBannersBaseUrl = "https://banners.nclabs.dev";
inline constexpr const char* kSpeedtestBaseUrl = "https://speedtest.nclabs.dev";
inline constexpr const char* kGalleryBaseUrl = "https://gallery.nclabs.dev";
inline constexpr const char* kMetadataBaseUrl = "https://metadata.nclabs.dev";
inline constexpr const char* kYtdlBaseUrl = "https://ytdl.nclabs.dev";
inline constexpr const char* kLegacyApiBaseUrl = "https://switchu-api.nclabs.dev";

// Catalog and feature endpoint URLs
inline constexpr const char* kThemeCatalogDefaultUrl = "https://themes.nclabs.dev/omnilaunch.json";
inline constexpr const char* kThemeCatalogFallbackUrl = "https://themes.nclabs.dev/index.json";
inline constexpr const char* kIconsCatalogUrl = "https://icons.nclabs.dev/icons.json";
inline constexpr const char* kLegacyIconsCatalogUrl = "https://themes.nclabs.dev/icons.json";
inline constexpr const char* kBannersCatalogUrl = "https://banners.nclabs.dev/banners.json";
inline constexpr const char* kLegacyBannersCatalogUrl = "https://themes.nclabs.dev/banners.json";
inline constexpr const char* kSpeedtestBase = "https://speedtest.nclabs.dev/speedtest/";
inline constexpr const char* kLegacySpeedtestBase = "https://themes.nclabs.dev/speedtest/";

// Parse hostname from an HTTPS URL with strict authority and RFC 3986 validation.
// Security requirements:
// - Scheme must be strictly HTTPS (case-insensitive ASCII "https://").
// - Whitespace, control characters, backslashes, and percent-encoding in authority are rejected.
// - Userinfo (@) in authority is explicitly rejected.
// - Nonstandard ports are rejected; only default port 443 (:443) is accepted.
// - Hostname must adhere to canonical DNS label format (alphanumeric, hyphens, non-consecutive dots).
// - Returns lowercased canonical host, or empty string if malformed/untrusted.
inline std::string extractHttpsHost(const std::string& url) {
    if (url.size() < 8) return {};

    // 1. Strict HTTPS scheme validation
    const char* scheme = "https://";
    for (size_t i = 0; i < 8; ++i) {
        char c = url[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
        if (c != scheme[i]) return {};
    }

    // 2. Reject control characters, whitespace, or backslashes anywhere in the URL
    for (char c : url) {
        const unsigned char uc = static_cast<unsigned char>(c);
        if (uc <= 32 || uc >= 127 || c == '\\') return {};
    }

    // 3. Locate authority boundary (ends at '/', '?', '#', or end-of-string)
    const size_t hostStart = 8;
    const size_t authEnd = url.find_first_of("/?#", hostStart);
    const std::string authority = (authEnd == std::string::npos)
        ? url.substr(hostStart)
        : url.substr(hostStart, authEnd - hostStart);

    if (authority.empty()) return {};

    // 4. Explicitly reject userinfo (@) or percent-encoded characters in authority
    if (authority.find('@') != std::string::npos) return {};
    if (authority.find('%') != std::string::npos) return {};

    std::string host;

    // 5. Check for IPv6 literal: [address]
    if (authority[0] == '[') {
        const size_t closeBracket = authority.find(']');
        if (closeBracket == std::string::npos) return {};
        host = authority.substr(0, closeBracket + 1);
        const std::string remainder = authority.substr(closeBracket + 1);
        if (!remainder.empty()) {
            if (remainder != ":443") return {}; // Only standard HTTPS port 443 is accepted
        }
    } else {
        // Disallow stray brackets in standard hostnames
        if (authority.find('[') != std::string::npos || authority.find(']') != std::string::npos) return {};

        // Parse optional port (:port)
        const size_t colon = authority.find(':');
        if (colon != std::string::npos) {
            // Only a single colon is allowed for non-IPv6 authorities
            if (authority.rfind(':') != colon) return {};
            const std::string portStr = authority.substr(colon + 1);
            if (portStr != "443") return {}; // Explicit rejection of nonstandard ports
            host = authority.substr(0, colon);
        } else {
            host = authority;
        }
    }

    if (host.empty() || host.size() > 253) return {};

    // 6. Hostname structure validation (for non-IPv6)
    if (host[0] != '[') {
        if (host.front() == '.' || host.back() == '.' || host.front() == '-' || host.back() == '-') return {};
        if (host.find("..") != std::string::npos) return {};

        // Validate each dot-separated label
        size_t labelStart = 0;
        while (labelStart < host.size()) {
            size_t labelEnd = host.find('.', labelStart);
            if (labelEnd == std::string::npos) labelEnd = host.size();
            const size_t labelLen = labelEnd - labelStart;
            if (labelLen < 1 || labelLen > 63) return {};
            if (host[labelStart] == '-' || host[labelEnd - 1] == '-') return {};

            for (size_t i = labelStart; i < labelEnd; ++i) {
                char c = host[i];
                const bool isAlpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
                const bool isDigit = (c >= '0' && c <= '9');
                const bool isHyphen = (c == '-');
                if (!isAlpha && !isDigit && !isHyphen) return {};
            }
            labelStart = labelEnd + 1;
        }
    }

    // Convert host to lowercase
    for (char& c : host) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    }

    return host;
}

// Extract path portion from URL (starting with '/').
inline std::string extractUrlPath(const std::string& url) {
    const size_t hostStart = url.find("://");
    if (hostStart == std::string::npos) return "/";
    const size_t pathStart = url.find('/', hostStart + 3);
    if (pathStart == std::string::npos) return "/";
    const size_t queryStart = url.find_first_of("?#", pathStart);
    return (queryStart == std::string::npos)
        ? url.substr(pathStart)
        : url.substr(pathStart, queryStart - pathStart);
}

// Check if a URL belongs to recognized official OmniLaunch infrastructure.
// Does NOT imply console credentials should be forwarded (see shouldForwardClientCredentials).
inline bool isOfficialDestination(const std::string& url) {
    const std::string host = extractHttpsHost(url);
    if (host.empty()) return false;
    return (host == kThemesHost ||
            host == kIconsHost ||
            host == kBannersHost ||
            host == kSpeedtestHost ||
            host == kGalleryHost ||
            host == kMetadataHost ||
            host == kYtdlHost ||
            host == kLegacyApiHost ||
            host == kOmniLaunchApiHost);
}

// Check whether console client authentication credentials (X-SwitchU-Key, X-OmniLaunch-Key)
// should be attached to this request.
// Security rules:
// - Must be HTTPS-only.
// - Must exactly match official authenticated endpoints.
// - admin.nclabs.dev and status.nclabs.dev are explicitly EXCLUDED.
// - Public image assets (.png, .jpg, etc.) and public banners.nclabs.dev are EXCLUDED.
inline bool shouldForwardClientCredentials(const std::string& url) {
    const std::string host = extractHttpsHost(url);
    if (host.empty()) return false;

    // Never send console keys to administrative or status endpoints
    if (host == kAdminHost || host == kStatusHost) {
        return false;
    }

    // Public catalog & image domain: banners.nclabs.dev serves only public assets
    if (host == kBannersHost) {
        return false;
    }

    // Public image assets on any host do not receive credentials
    const std::string path = extractUrlPath(url);
    const size_t lastSlash = path.rfind('/');
    const size_t dot = path.rfind('.');
    if (dot != std::string::npos && (lastSlash == std::string::npos || dot > lastSlash)) {
        std::string ext = path.substr(dot);
        for (char& c : ext) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
        }
        if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".webp" ||
            ext == ".bmp" || ext == ".gif" || ext == ".svg" || ext == ".ico") {
            return false;
        }
    }

    // Authenticated official hosts
    return (host == kGalleryHost ||
            host == kMetadataHost ||
            host == kYtdlHost ||
            host == kLegacyApiHost ||
            host == kOmniLaunchApiHost ||
            host == kThemesHost ||
            host == kIconsHost ||
            host == kSpeedtestHost);
}

} // namespace switchu::endpoints
