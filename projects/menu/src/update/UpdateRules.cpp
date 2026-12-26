#include "update/UpdateRules.hpp"

#include "themeshop/ZipReader.hpp"

#include <algorithm>
#include <cctype>

namespace update::rules {
namespace {

std::string lowered(const std::string& text) {
    std::string out = text;
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

std::string normalizedProfilePath(std::string path) {
    std::replace(path.begin(), path.end(), '\\', '/');
    while (path.rfind("./", 0) == 0) path.erase(0, 2);
    return path;
}

// Lower-case hex, 64 characters. The GitHub API digest must carry its
// algorithm prefix; a bare value is not accepted.
bool normalizeSha256(std::string& digest) {
    if (digest.rfind("sha256:", 0) != 0) return false;
    digest.erase(0, 7);
    if (digest.size() != 64) return false;
    for (char& c : digest) {
        if (c >= 'A' && c <= 'F') c = static_cast<char>(c - 'A' + 'a');
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

} // namespace

bool containsDevFastMarker(const std::string& text) {
    return lowered(text).find("dev-fast") != std::string::npos;
}

bool isNonDistributableProfileManifest(const std::string& path, const std::string& bytes) {
    const std::string norm = normalizedProfilePath(path);
    if (norm != "switch/OmniLaunch/build-profile.json" && norm != "build-profile.json")
        return false;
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

bool stagedPackageRefused(const std::string& archivePath, std::string& reason) {
    // Menu/Cards packages are defined by the stager's atmosphere/ and switch/
    // roots. The Manager accepts a root build-profile.json too, but the Menu
    // stager refuses every root-level entry in inspectZipFile before this check,
    // and no producer writes a root profile (tools/build-inside.sh). The one
    // recognized location here is therefore the switch/ path; keeping the root
    // path in this loop only claimed a check the production order never reached.
    static const char* const kProfilePaths[] = {
        "switch/OmniLaunch/build-profile.json",
    };
    for (const char* path : kProfilePaths) {
        const themeshop::ZipEntryReadResult entry =
            themeshop::readZipEntryFile(archivePath, path);
        if (!entry.error.empty()) {
            reason = "update package profile could not be read: " + entry.error;
            return true;
        }
        if (!entry.found) continue;
        if (isNonDistributableProfileManifest(path, entry.bytes)) {
            reason = "update package is not distributable (dev-fast profile)";
            return true;
        }
    }
    return false;
}

bool releaseRefused(const std::string& version, const std::string& title) {
    return containsDevFastMarker(version) || containsDevFastMarker(title);
}

bool selectReleaseAsset(const nlohmann::json& assets, SelectedAsset& out, std::string& error) {
    if (!assets.is_array()) return true;
    for (const auto& asset : assets) {
        if (!asset.is_object()) continue;
        const auto assetName = asset.find("name");
        const auto url = asset.find("browser_download_url");
        if (assetName == asset.end() || !assetName->is_string()) continue;
        if (url == asset.end() || !url->is_string()) continue;
        const std::string fileName = assetName->get<std::string>();
        if (fileName.size() < 4 || fileName.compare(fileName.size() - 4, 4, ".zip") != 0)
            continue;
        // The Manager ignores a dev-fast asset even next to a normal one, so a
        // diagnostic package can never be the one selected.
        if (containsDevFastMarker(fileName)) continue;
        const std::string href = url->get<std::string>();
        if (href.rfind("https://", 0) != 0) continue;   // never a plain-HTTP payload

        const auto digest = asset.find("digest");
        if (digest == asset.end() || !digest->is_string()) {
            error = "release ZIP has no published SHA-256 checksum";
            return false;
        }
        std::string sha = digest->get<std::string>();
        const bool prefixed = sha.rfind("sha256:", 0) == 0;
        if (!normalizeSha256(sha)) {
            error = prefixed
                        ? "release ZIP has an invalid SHA-256 checksum"
                        : "release ZIP checksum is not SHA-256";
            return false;
        }

        out.found = true;
        out.url = href;
        out.sha256 = std::move(sha);
        const auto size = asset.find("size");
        if (size != asset.end() && size->is_number_unsigned())
            out.sizeBytes = size->get<std::uint64_t>();
        return true;
    }
    return true;
}

} // namespace update::rules
