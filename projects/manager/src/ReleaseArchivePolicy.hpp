#pragma once

// Host-testable release archive path/profile policy shared by the Switch Manager
// updater and the Manager archive-extraction regression test.

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <string>

namespace switchu::manager::archive_policy {

inline std::string lowerCopy(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

inline bool containsDevFastMarker(const std::string& text) {
    return lowerCopy(text).find("dev-fast") != std::string::npos;
}

inline std::string normalizeArchivePath(std::string raw) {
    std::replace(raw.begin(), raw.end(), '\\', '/');
    while (raw.rfind("./", 0) == 0) raw.erase(0, 2);
    if (raw.rfind("sd_out/", 0) == 0) raw.erase(0, 7);
    return raw;
}

inline std::string safeRelativePath(std::string raw) {
    raw = normalizeArchivePath(std::move(raw));
    if (raw.empty() || raw.front() == '/' || raw.find(':') != std::string::npos)
        return {};
    std::filesystem::path path(raw);
    for (const auto& part : path) {
        if (part == ".." || part == ".") return {};
    }
    const bool daemon = raw.rfind("atmosphere/contents/0100000000001000/", 0) == 0;
    const bool menu = raw.rfind("switch/OmniLaunch/", 0) == 0 || raw.rfind("switch/SwitchU/", 0) == 0;
    const bool manager = raw.rfind("switch/OmniLaunch-Manager/", 0) == 0 || raw.rfind("switch/SwitchU-Manager/", 0) == 0;
    return daemon || menu || manager ? raw : std::string();
}

inline bool isProfileManifestPath(const std::string& rawPath) {
    const std::string norm = normalizeArchivePath(rawPath);
    return norm == "switch/OmniLaunch/build-profile.json" || norm == "build-profile.json";
}

inline bool isNonDistributableProfileManifest(const std::string& rawPath, const std::string& bytes) {
    if (!isProfileManifestPath(rawPath)) return false;
    try {
        const auto doc = nlohmann::json::parse(bytes);
        if (!doc.is_object()) return true;
        if (!doc.value("distributable", true)) return true;
        if (containsDevFastMarker(doc.value("profile", ""))) return true;
    } catch (...) {
        return true;
    }
    return false;
}

} // namespace switchu::manager::archive_policy
