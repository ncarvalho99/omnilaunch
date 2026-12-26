#include "ImageCompleteness.hpp"
#include <nxui/core/ImageDecode.hpp>
#include <nxui/third_party/stb/stb_image.h>
#include "SteamGridDbManager.hpp"

#include "ArtworkCache.hpp"
#include "core/DebugLog.hpp"
#include "gallery/GameGalleryClient.hpp"
#include "themeshop/ThemeHttp.hpp"
#include "details/MetadataFailure.hpp"

#include <nxui/core/I18n.hpp>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <list>
#include <nlohmann/json.hpp>
#include <set>
#include <system_error>

namespace {

static SteamGridDbManager::PostMetadataRenameHookFn s_postMetaRenameHookFn = nullptr;

constexpr const char* kApiBase = "https://www.steamgriddb.com/api/v2";
constexpr int kMatcherVersion = SteamGridDbManager::kMatcherVersion;

bool looksLikeHttpsClockFailure(const std::string& error) {
    if (error.empty())
        return true;
    std::string lower = error;
    for (char& c : lower)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return lower.find("ssl") != std::string::npos
        || lower.find("tls") != std::string::npos
        || lower.find("certificate") != std::string::npos
        || lower.find("cert verify") != std::string::npos
        || lower.find("peer certificate") != std::string::npos
        || lower.find("certificate has expired") != std::string::npos
        || lower.find("https failed") != std::string::npos;
}

// Wrong console clocks break TLS to SteamGridDB (PoloNX #131) and used to surface as a blank
// picker error (empty curl what()). Point people at System clock sync.
std::string friendlySteamGridDbTransportError(const std::string& error) {
    if (!looksLikeHttpsClockFailure(error))
        return error.empty() ? "SteamGridDB search failed." : error;
    return nxui::I18n::instance().tr(
        "settings.steamgriddb.https_clock_hint",
        "HTTPS failed. If the console clock is wrong, fix it in Settings > System "
        "(Synchronize Clock via Internet, or set the date and time yourself).");
}

std::string titleDirectory(std::uint64_t titleId) {
    char id[17]{};
    std::snprintf(id, sizeof(id), "%016llX", static_cast<unsigned long long>(titleId));
    return std::string(SteamGridDbManager::kCacheRoot) + "/" + id;
}

std::string percentEncode(const std::string& value) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(value.size() * 2);
    for (unsigned char c : value) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 15]);
        }
    }
    return out;
}

std::string normalized(std::string value) {
    std::string out;
    out.reserve(value.size());
    for (unsigned char c : value) {
        if (c >= 128 || std::isalnum(c))
            out.push_back(c < 128 ? static_cast<char>(std::tolower(c)) : static_cast<char>(c));
    }
    return out;
}

std::set<std::string> titleTokens(const std::string& value) {
    std::set<std::string> tokens;
    std::string token;
    for (unsigned char c : value) {
        if (c >= 128 || std::isalnum(c)) {
            token.push_back(c < 128 ? static_cast<char>(std::tolower(c)) : static_cast<char>(c));
        } else if (!token.empty()) {
            tokens.insert(std::move(token));
            token.clear();
        }
    }
    if (!token.empty()) tokens.insert(std::move(token));
    return tokens;
}

float titleSimilarity(const std::string& requested, const std::string& candidate) {
    if (!requested.empty() && requested == candidate) return 1.f;
    const std::string a = normalized(requested);
    const std::string b = normalized(candidate);
    if (a.empty() || b.empty()) return 0.f;
    if (a == b) return 1.f;

    const auto aTokens = titleTokens(requested);
    const auto bTokens = titleTokens(candidate);
    if (aTokens.empty() || bTokens.empty()) return 0.f;

    int intersection = 0;
    for (const auto& token : aTokens)
        if (bTokens.count(token)) ++intersection;
    const int unionCount = static_cast<int>(aTokens.size() + bTokens.size()) - intersection;
    const int smallerCount = static_cast<int>(std::min(aTokens.size(), bTokens.size()));
    const float jaccard = unionCount > 0 ? static_cast<float>(intersection) / unionCount : 0.f;
    const float coverage = smallerCount > 0 ? static_cast<float>(intersection) / smallerCount : 0.f;

    // Containment helps with harmless edition/subtitle suffixes, but only when
    // the shorter normalized title still represents most of the longer one.
    const std::size_t shorter = std::min(a.size(), b.size());
    const std::size_t longer = std::max(a.size(), b.size());
    const bool contained = a.find(b) != std::string::npos || b.find(a) != std::string::npos;
    const float containmentRatio = longer > 0 ? static_cast<float>(shorter) / longer : 0.f;
    const float tokenScore = coverage * 0.65f + jaccard * 0.35f;
    return contained && containmentRatio >= 0.68f
        ? std::max(tokenScore, 0.84f)
        : tokenScore;
}

nlohmann::json apiData(const std::string& url, const std::list<std::string>& headers) {
    auto body = themeshop::http::getText(url, headers);
    auto json = nlohmann::json::parse(body);
    if (!json.value("success", false)) {
        std::string error = "SteamGridDB request failed";
        if (json.contains("errors") && json["errors"].is_array() && !json["errors"].empty())
            error = json["errors"].front().get<std::string>();
        throw std::runtime_error(error);
    }
    return json.value("data", nlohmann::json::array());
}

// This fork reaches SteamGridDB through its own gallery service, which needs no
// personal key. Upstream 1.2 talks to the public API directly and therefore
// requires one; keeping only that made artwork unavailable to every user who
// had not registered an account. The proxy is the default and the direct API is
// used only when the player has configured a key, which also unlocks logos: the
// proxy exposes searches, heroes and grids, and has no logo endpoint.
constexpr const char* kProxyBase = GameGalleryClient::kServiceUrl;

nlohmann::json proxyData(const std::string& url, const char* member,
                         const std::list<std::string>& headers) {
    auto body = themeshop::http::getText(url, headers);
    auto json = nlohmann::json::parse(body);
    const auto it = json.find(member);
    if (it == json.end() || !it->is_array())
        throw std::runtime_error("Artwork service response is invalid");
    return *it;
}

struct Backend {
    bool proxy = true;
    std::list<std::string> headers;
};

Backend makeBackend(const std::string& apiKey) {
    Backend backend;
    backend.proxy = apiKey.empty();
    backend.headers.push_back("Accept: application/json");
    if (!backend.proxy)
        backend.headers.push_front("Authorization: Bearer " + apiKey);
    return backend;
}

nlohmann::json searchGames(const Backend& backend, const std::string& query) {
    if (!backend.proxy)
        return apiData(std::string(kApiBase) + "/search/autocomplete/" + percentEncode(query),
                       backend.headers);
    return proxyData(std::string(kProxyBase) + "/v1/search?query=" + percentEncode(query),
                     "games", backend.headers);
}

nlohmann::json listArtwork(const Backend& backend, long long gameId,
                           SteamGridDbManager::ArtworkKind kind) {
    using ArtworkKind = SteamGridDbManager::ArtworkKind;
    if (!backend.proxy) {
        const char* endpoint = kind == ArtworkKind::Hero  ? "/heroes"
                             : kind == ArtworkKind::Logo  ? "/logos"
                             : kind == ArtworkKind::Cover ? "/grids" : "/icons";
        std::string url = std::string(kApiBase) + endpoint + "/game/" + std::to_string(gameId)
                        + "?nsfw=false&humor=false";
        if (kind == ArtworkKind::Cover)
            url += "&dimensions=600x900&types=static&mimes=image/png,image/jpeg";
        else if (kind != ArtworkKind::Icon)
            url += "&types=static";
        url += (kind == ArtworkKind::Hero || kind == ArtworkKind::Cover)
            ? "&mimes=image/png,image/jpeg" : "&mimes=image/png";
        return apiData(url, backend.headers);
    }
    if (kind == ArtworkKind::Logo)
        throw std::runtime_error("Logos need a SteamGridDB API key");
    const char* member = kind == ArtworkKind::Hero ? "heroes" : "grids";
    std::string url = std::string(kProxyBase) + "/v1/games/" + std::to_string(gameId) + "/"
                    + member;
    // Icons are drawn in a square tile, so ask the grid endpoint for the square
    // dimension instead of the default 600x900 portrait covers.
    if (kind == ArtworkKind::Icon)
        url += "?dimensions=1024x1024";
    else if (kind == ArtworkKind::Cover)
        url += "?dimensions=600x900";
    return proxyData(url, member, backend.headers);
}

std::string stripPackagingTags(std::string text) {
    auto eraseCaseInsensitive = [](std::string& s, const std::string& pat) {
        auto it = std::search(
            s.begin(), s.end(), pat.begin(), pat.end(),
            [](char ch1, char ch2) { return std::tolower((unsigned char)ch1) == std::tolower((unsigned char)ch2); });
        while (it != s.end()) {
            s.erase(it, it + pat.size());
            it = std::search(
                s.begin(), s.end(), pat.begin(), pat.end(),
                [](char ch1, char ch2) { return std::tolower((unsigned char)ch1) == std::tolower((unsigned char)ch2); });
        }
    };
    eraseCaseInsensitive(text, "(port)");
    eraseCaseInsensitive(text, "[port]");
    eraseCaseInsensitive(text, "(v0)");
    eraseCaseInsensitive(text, "[v0]");
    eraseCaseInsensitive(text, "(v1.0)");
    eraseCaseInsensitive(text, "(v1.0.0)");

    std::string out;
    bool lastSpace = true;
    for (char c : text) {
        if (std::isspace(static_cast<unsigned char>(c)) || c == '-') {
            if (!lastSpace && !out.empty()) {
                out.push_back(' ');
                lastSpace = true;
            }
        } else {
            out.push_back(c);
            lastSpace = false;
        }
    }
    if (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

const nlohmann::json* chooseGame(const nlohmann::json& games, const std::string& title,
                                 float& outScore, std::string& outClosest,
                                 bool& outAmbiguous) {
    constexpr float kMinimumMatchScore = 0.78f;
    outScore = 0.f;
    outClosest.clear();
    outAmbiguous = false;
    if (!games.is_array() || games.empty()) return nullptr;

    const std::string alias = SteamGridDbManager::expandQueryAlias(title);
    const std::string targetTitle = !alias.empty() ? alias : title;
    const std::string targetNorm = normalized(targetTitle);
    const std::string titleNorm = normalized(title);

    const nlohmann::json* best = nullptr;
    float secondBestScore = 0.f;
    for (const auto& game : games) {
        if (!game.is_object() || !game.contains("id")) continue;
        const std::string gname = game.value("name", std::string());
        const std::string gnorm = normalized(gname);

        float score = titleSimilarity(title, gname);
        if (!alias.empty()) {
            score = std::max(score, titleSimilarity(alias, gname));
        }

        if (gnorm == targetNorm || gnorm == titleNorm) {
            score = 1.0f;
        } else if (gnorm.rfind(targetNorm, 0) == 0 && score < 0.98f) {
            score = std::max(score, 0.96f);
        }

        // Heavy penalty for conflicting sequel numbers or subtitles
        const std::string& effectiveRequested = !alias.empty() ? alias : title;
        if (SteamGridDbManager::hasSequelMismatch(effectiveRequested, gname)) {
            score = std::min(score * 0.40f, 0.45f);
        }

        // Penalty for mods of other games (e.g. "GTA IV: San Andreas (Mod)")
        if (gnorm.find("mod") != std::string::npos && targetNorm.find("mod") == std::string::npos) {
            score = std::min(score * 0.50f, 0.50f);
        }

        if (game.value("verified", false) && score < 1.f)
            score = std::min(1.f, score + 0.02f);

        if (!best || score > outScore) {
            secondBestScore = outScore;
            best = &game;
            outScore = score;
            outClosest = gname;
        } else if (score > secondBestScore) {
            secondBestScore = score;
        }
    }
    outAmbiguous = outScore < 0.999f && secondBestScore >= outScore - 0.04f;
    if (outAmbiguous) return nullptr;
    return outScore >= kMinimumMatchScore ? best : nullptr;
}

[[maybe_unused]] bool cacheUsesCurrentMatcher(std::uint64_t titleId) {
    std::ifstream input(titleDirectory(titleId) + "/metadata.json");
    if (!input.is_open()) return false;
    try {
        nlohmann::json metadata;
        input >> metadata;
        const bool manuallySelected = metadata.contains("selectedHeroId")
                                   || metadata.contains("selectedLogoId")
                                   || metadata.contains("selectedCoverId")
                                   || metadata.contains("selectedIconId");
        return manuallySelected
            || metadata.value("matcherVersion", 0) == kMatcherVersion;
    } catch (...) {
        return false;
    }
}

[[maybe_unused]] bool artworkWasChosenByHand(std::uint64_t titleId) {
    std::ifstream input(titleDirectory(titleId) + "/metadata.json");
    if (!input.is_open()) return false;
    try {
        nlohmann::json metadata;
        input >> metadata;
        return metadata.contains("selectedHeroId")
            || metadata.contains("selectedLogoId")
            || metadata.contains("selectedCoverId")
            || metadata.contains("selectedIconId");
    } catch (...) {
        return false;
    }
}



[[maybe_unused]] void removeCachedArtwork(std::uint64_t titleId) {
    std::error_code ec;
    const std::string hero = SteamGridDbManager::heroPath(titleId);
    const std::string logo = SteamGridDbManager::logoPath(titleId);
    std::filesystem::remove(hero, ec);
    ec.clear();
    std::filesystem::remove(logo, ec);
    ec.clear();
    std::filesystem::remove(hero + ".1280x720.rgba-cache", ec);
    ec.clear();
    std::filesystem::remove(logo + ".640x180.rgba-cache", ec);
    ec.clear();
    std::filesystem::remove(titleDirectory(titleId) + "/metadata.json", ec);
}

const nlohmann::json* chooseImage(const nlohmann::json& images, bool portrait) {
    if (!images.is_array()) return nullptr;
    const nlohmann::json* best = nullptr;
    long bestScore = -1000000;
    for (const auto& image : images) {
        if (!image.is_object() || !image.contains("url")) continue;
        std::string url = image.value("url", std::string());
        std::string lowerUrl = url;
        std::transform(lowerUrl.begin(), lowerUrl.end(), lowerUrl.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        const std::size_t query = lowerUrl.find('?');
        if (query != std::string::npos) lowerUrl.resize(query);
        const bool supported = lowerUrl.ends_with(".png")
                            || lowerUrl.ends_with(".jpg")
                            || lowerUrl.ends_with(".jpeg");
        if (!supported) continue;
        const int w = image.value("width", 0);
        const int h = image.value("height", 0);
        const bool orientationOk = portrait ? (h > w) : (w >= h);
        const long score = image.value("score", 0L)
                         + image.value("upvotes", 0L)
                         - image.value("downvotes", 0L)
                         + (orientationOk ? 100000L : 0L);
        if (!best || score > bestScore) {
            best = &image;
            bestScore = score;
        }
    }
    return best;
}

std::vector<const nlohmann::json*> rankedImages(const nlohmann::json& images,
                                                bool requireLandscape) {
    std::vector<const nlohmann::json*> ranked;
    if (!images.is_array()) return ranked;
    for (const auto& image : images) {
        if (!image.is_object() || !image.contains("url")) continue;
        std::string url = image.value("url", std::string());
        std::transform(url.begin(), url.end(), url.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        const std::size_t query = url.find('?');
        if (query != std::string::npos) url.resize(query);
        if (!url.ends_with(".png") && !url.ends_with(".jpg") && !url.ends_with(".jpeg"))
            continue;
        const int w = image.value("width", 0);
        const int h = image.value("height", 0);
        if (w > 0 && h > 0 && !nxui::image::sizeAllowed(w, h, "candidate"))
            continue;
        if (requireLandscape && w > 0 && h > 0 && w < h)
            continue;
        ranked.push_back(&image);
    }
    std::stable_sort(ranked.begin(), ranked.end(), [](const auto* a, const auto* b) {
        const long scoreA = a->value("score", 0L) + a->value("upvotes", 0L)
                          - a->value("downvotes", 0L);
        const long scoreB = b->value("score", 0L) + b->value("upvotes", 0L)
                          - b->value("downvotes", 0L);
        return scoreA > scoreB;
    });
    return ranked;
}

static std::mutex s_metadataFileMutex;
static std::unordered_map<std::uint64_t, std::uint64_t> s_bindingGenerations;

// A metadata file is usable only if it parses to a JSON object. Existence alone
// proves nothing: an interrupted write can leave a present but truncated file.
static bool loadMetadataObject(const std::string& path, nlohmann::json& out) {
    std::ifstream input(path);
    if (!input.is_open()) return false;
    try {
        nlohmann::json parsed;
        input >> parsed;
        if (!parsed.is_object()) return false;
        out = std::move(parsed);
        return true;
    } catch (...) {
        return false;
    }
}

static bool mutateMetadataLocked(std::uint64_t titleId, const std::function<bool(nlohmann::json&)>& mutator) {
    if (titleId == 0) return false;
    std::error_code ec;
    const std::string dir = titleDirectory(titleId);
    std::filesystem::create_directories(dir, ec);
    const std::string target = dir + "/metadata.json";
    const std::string bak = dir + "/metadata.json.bak";
    nlohmann::json metadata = nlohmann::json::object();
    // Prefer a valid target, then a valid backup. A present-but-corrupt target
    // must not hide a recoverable backup.
    nlohmann::json targetDoc, bakDoc;
    const bool targetValid = loadMetadataObject(target, targetDoc);
    const bool bakValid = loadMetadataObject(bak, bakDoc);
    if (targetValid) metadata = std::move(targetDoc);
    else if (bakValid) metadata = std::move(bakDoc);
    if (!mutator(metadata)) return false;
    static std::atomic<std::uint64_t> s_fileSeq{0};
    const std::string tmp = dir + "/metadata.json.tmp." + std::to_string(++s_fileSeq);
    {
        std::ofstream output(tmp, std::ios::trunc);
        if (!output.is_open()) return false;
        output << metadata.dump(2);
        output.flush();
        if (!output.good()) {
            output.close();
            std::filesystem::remove(tmp, ec);
            return false;
        }
    }
    // Rename existing target to .bak first if target exists, preventing data loss on FAT32 replacement
    const bool targetExists = std::filesystem::exists(target, ec);
    bool backupCreated = false;
    if (targetExists && !targetValid && bakValid) {
        // The only recoverable copy is the backup (already merged into 'metadata'
        // and the staged tmp). Keep it until the new target is verified; discard
        // only the unusable target.
        std::error_code rmEc;
        std::filesystem::remove(target, rmEc);
        if (rmEc) {
            std::filesystem::remove(tmp, ec);
            return false;
        }
    } else if (targetExists) {
        std::error_code bakEc;
        std::filesystem::remove(bak, bakEc);
        std::filesystem::rename(target, bak, bakEc);
        if (bakEc) {
            std::filesystem::remove(tmp, ec);
            return false;
        }
        backupCreated = true;
    }
    ec.clear();
    std::filesystem::rename(tmp, target, ec);
    if (ec) {
        if (backupCreated) {
            std::error_code rstEc;
            std::filesystem::rename(bak, target, rstEc);
        }
        std::filesystem::remove(tmp, ec);
        return false;
    }
    try {
        if (s_postMetaRenameHookFn) s_postMetaRenameHookFn();
    } catch (...) {}
    try {
        // Remove either a backup created in this transaction or an orphan .bak
        // left behind by an interrupted prior replacement, but only once the new
        // target reads back as the exact committed document. Anything less keeps
        // the backup: when publication validity is uncertain, recoverable data wins.
        nlohmann::json committed;
        if (loadMetadataObject(target, committed) && committed == metadata) {
            std::error_code delBakEc;
            std::filesystem::remove(bak, delBakEc);
        }
    } catch (...) {}
    return true;
}

nlohmann::json readMetadata(std::uint64_t titleId) {
    if (titleId == 0) return nlohmann::json::object();
    std::lock_guard<std::mutex> lk(s_metadataFileMutex);
    const std::string target = titleDirectory(titleId) + "/metadata.json";
    const std::string bak = titleDirectory(titleId) + "/metadata.json.bak";
    nlohmann::json doc;
    if (loadMetadataObject(target, doc)) return doc;
    if (loadMetadataObject(bak, doc)) return doc;
    return nlohmann::json::object();
}

static bool stageWithBackupHelper(const std::string& stagedPath, const std::string& destination,
                                    SteamGridDbManager::ArtworkPublicationBackup& pub) {
    std::error_code ec;
    const std::string bak = destination + ".bak";
    const bool targetExists = std::filesystem::exists(destination, ec);
    pub.destination = destination;
    pub.bak = bak;
    pub.backupActive = false;
    pub.destinationPublished = false;

    if (targetExists) {
        std::error_code bakEc;
        std::filesystem::remove(bak, bakEc);
        std::filesystem::rename(destination, bak, bakEc);
        if (bakEc) {
            std::filesystem::remove(stagedPath, ec);
            return false; // Fail closed if backup cannot be established
        }
        pub.backupActive = true;
    }
    ec.clear();
    std::filesystem::rename(stagedPath, destination, ec);
    if (ec) {
        if (pub.backupActive) {
            std::error_code rstEc;
            std::filesystem::rename(bak, destination, rstEc);
            pub.backupActive = false;
        }
        std::filesystem::remove(stagedPath, ec);
        return false;
    }
    pub.destinationPublished = true;
    return true;
}

static bool stageAndRename(const std::string& stagedPath, const std::string& destination) {
    SteamGridDbManager::ArtworkPublicationBackup pub;
    if (!stageWithBackupHelper(stagedPath, destination, pub))
        return false;
    pub.commit();
    return true;
}

bool isValidImageBytes(const std::vector<std::uint8_t>& bytes) {
    if (bytes.size() < 8) return false;
    // PNG signature: 89 50 4E 47 0D 0A 1A 0A
    if (bytes[0] == 0x89 && bytes[1] == 'P' && bytes[2] == 'N' && bytes[3] == 'G' &&
        bytes[4] == 0x0D && bytes[5] == 0x0A && bytes[6] == 0x1A && bytes[7] == 0x0A) {
        return true;
    }
    // JPEG signature: FF D8 FF
    if (bytes[0] == 0xFF && bytes[1] == 0xD8 && bytes[2] == 0xFF) {
        return true;
    }
    // WebP signature: RIFF....WEBP
    if (bytes.size() >= 12 && bytes[0] == 'R' && bytes[1] == 'I' && bytes[2] == 'F' && bytes[3] == 'F' &&
        bytes[8] == 'W' && bytes[9] == 'E' && bytes[10] == 'B' && bytes[11] == 'P') {
        return true;
    }
    return false;
}

bool saveBytes(const std::string& path, const std::vector<std::uint8_t>& bytes) {
    if (bytes.empty() || !isValidImageBytes(bytes)) return false;
    static std::atomic<std::uint64_t> s_saveSeq{0};
    const std::string tmp = path + ".tmp." + std::to_string(++s_saveSeq);
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) return false;
        out.write(reinterpret_cast<const char*>(bytes.data()),
                  static_cast<std::streamsize>(bytes.size()));
        out.flush();
        if (!out.good()) {
            out.close();
            std::error_code rmEc;
            std::filesystem::remove(tmp, rmEc);
            return false;
        }
    }
    return stageAndRename(tmp, path);
}

[[maybe_unused]] bool fetchImage(const nlohmann::json& images, bool portrait,
                const std::string& path,
                const themeshop::http::ProgressCallback& onProgress = {}) {
    const auto* image = chooseImage(images, portrait);
    if (!image) return false;
    const std::string url = image->value("url", std::string());
    if (url.empty()) return false;
    return saveBytes(path, themeshop::http::getBytes(url, {}, onProgress));
}

bool prepareArtwork(SteamGridDbManager::ArtworkKind kind, const std::string& path) {
    if (kind == SteamGridDbManager::ArtworkKind::Hero)
        return steamgriddb::artwork::prepare(path, 1280, 720, true);
    if (kind == SteamGridDbManager::ArtworkKind::Logo)
        return steamgriddb::artwork::prepare(path, 640, 180, false);
    if (kind == SteamGridDbManager::ArtworkKind::Icon)
        return steamgriddb::artwork::prepare(path, 512, 512, true);
    return true;
}

static bool validateArtworkDecodable(const std::string& path, SteamGridDbManager::ArtworkKind kind) {
    if (SteamGridDbManager::probeArtwork(path, kind) != SteamGridDbManager::ArtworkStatus::Valid) {
        return false;
    }
    int w = 0, h = 0;
    nxui::image::DecodeError err = nxui::image::DecodeError::None;
    uint8_t* pixels = nxui::image::decodeFileEx(path.c_str(), 0, w, h, err);
    if (!pixels) {
        return false;
    }
    std::free(pixels);
    return w > 0 && h > 0;
}

struct SequelInfo {
    std::vector<std::string> numbers;
    std::string yearToken;
    std::string specialToken;
};

std::vector<std::string> orderedTitleTokens(const std::string& value) {
    std::vector<std::string> tokens;
    std::string token;
    for (unsigned char c : value) {
        if (c >= 128 || std::isalnum(c)) {
            token.push_back(c < 128 ? static_cast<char>(std::tolower(c)) : static_cast<char>(c));
        } else if (!token.empty()) {
            tokens.push_back(std::move(token));
            token.clear();
        }
    }
    if (!token.empty()) tokens.push_back(std::move(token));
    return tokens;
}

bool isYearToken(const std::string& tok) {
    if (tok.size() != 4) return false;
    for (char c : tok) if (!std::isdigit(static_cast<unsigned char>(c))) return false;
    int y = std::stoi(tok);
    return y >= 1950 && y <= 2040;
}

std::string romanToNumber(const std::string& tok) {
    if (tok == "viii") return "8";
    if (tok == "vii") return "7";
    if (tok == "vi") return "6";
    if (tok == "iv") return "4";
    if (tok == "v") return "5";
    if (tok == "iii") return "3";
    if (tok == "ii") return "2";
    if (tok == "ix") return "9";
    return "";
}

SequelInfo extractSequelInfo(const std::string& text) {
    SequelInfo info;
    const std::string norm = normalized(text);

    if (norm.find("sanandreas") != std::string::npos) info.specialToken = "sanandreas";
    else if (norm.find("vicecity") != std::string::npos) info.specialToken = "vicecity";

    const auto tokens = orderedTitleTokens(text);
    for (const auto& tok : tokens) {
        std::string roman = romanToNumber(tok);
        if (!roman.empty()) {
            info.numbers.push_back(roman);
            continue;
        }

        if (tok == "render96" || tok == "render" || tok == "v0" || tok == "v1") {
            continue;
        }

        bool allDigits = !tok.empty();
        for (char c : tok) {
            if (!std::isdigit(static_cast<unsigned char>(c))) {
                allDigits = false;
                break;
            }
        }

        if (allDigits) {
            if (isYearToken(tok)) {
                if (info.yearToken.empty()) info.yearToken = tok;
            } else {
                info.numbers.push_back(tok);
            }
        } else if (tok.size() > 1 && std::isdigit(static_cast<unsigned char>(tok.back()))) {
            std::size_t firstDigit = tok.find_first_of("0123456789");
            if (firstDigit != std::string::npos) {
                std::string num = tok.substr(firstDigit);
                if (isYearToken(num)) {
                    if (info.yearToken.empty()) info.yearToken = num;
                } else {
                    info.numbers.push_back(num);
                }
            }
        }
    }
    return info;
}

} // namespace

void SteamGridDbManager::ArtworkPublicationBackup::commit() {
    destinationPublished = false; // Disarm RAII rollback FIRST
    try {
        if (!bak.empty() && !destination.empty()) {
            // Existence is not publication validity. Drop the backup only when the
            // committed destination probes as a complete, decodable image; Invalid,
            // Deferred (I/O uncertainty) and Missing all keep the recoverable copy.
            if (SteamGridDbManager::probeArtwork(destination, ArtworkKind::None) == ArtworkStatus::Valid) {
                std::error_code ec;
                std::filesystem::remove(bak, ec);
                backupActive = false;
            }
        }
    } catch (...) {}
    try {
        steamgriddb::artwork::clearRefused(destination);
    } catch (...) {}
}

bool SteamGridDbManager::stageWithBackup(const std::string& stagedPath, const std::string& destination, ArtworkPublicationBackup& pub) {
    return stageWithBackupHelper(stagedPath, destination, pub);
}

bool SteamGridDbManager::stageAndRename(const std::string& stagedPath, const std::string& destination) {
    ArtworkPublicationBackup pub;
    if (!stageWithBackup(stagedPath, destination, pub))
        return false;
    pub.commit();
    return true;
}

nlohmann::json SteamGridDbManager::readMetadata(std::uint64_t titleId) {
    return ::readMetadata(titleId);
}

static SteamGridDbManager::AllocRefusalCounterFn s_allocRefusalsFn = nullptr;
static SteamGridDbManager::MetadataRefusalHookFn s_metaRefusalHookFn = nullptr;

void SteamGridDbManager::setAllocRefusalCounterFn(AllocRefusalCounterFn fn) {
    s_allocRefusalsFn = fn;
}

void SteamGridDbManager::setMetadataRefusalHookFn(MetadataRefusalHookFn fn) {
    s_metaRefusalHookFn = fn;
}

void SteamGridDbManager::setPostMetadataRenameHookFn(PostMetadataRenameHookFn fn) {
    s_postMetaRenameHookFn = fn;
}

unsigned SteamGridDbManager::sampleAllocRefusals() {
    if (s_allocRefusalsFn) return s_allocRefusalsFn();
    return nxui::image::allocRefusals();
}

SteamGridDbManager::ArtworkStatus SteamGridDbManager::probeArtwork(const std::string& path, ArtworkKind kind) {
    if (path.empty()) return ArtworkStatus::Missing;
    std::error_code ec;
    const bool exists = std::filesystem::exists(path, ec);
    if (ec) {
        return ArtworkStatus::Deferred;
    }
    if (!exists) {
        return ArtworkStatus::Missing;
    }

    const bool isReg = std::filesystem::is_regular_file(path, ec);
    if (ec) return ArtworkStatus::Deferred;
    if (!isReg) return ArtworkStatus::Invalid;

    const auto sz = std::filesystem::file_size(path, ec);
    if (ec) return ArtworkStatus::Deferred;

    // Stable 0-byte check
    if (sz == 0) {
        std::FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) return ArtworkStatus::Deferred;
        std::fseek(f, 0, SEEK_END);
        const long endPos = std::ftell(f);
        unsigned char dummy = 0;
        const std::size_t n = std::fread(&dummy, 1, 1, f);
        const bool err = (std::ferror(f) != 0);
        std::fclose(f);
        if (endPos == 0 && n == 0 && !err) {
            return ArtworkStatus::Invalid;
        }
        return ArtworkStatus::Deferred;
    }

    // Work / policy bound (walker limit)
    if (sz > steamgriddb::completeness::kMaxFileBytes) {
        return ArtworkStatus::Deferred;
    }

    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        return ArtworkStatus::Deferred;
    }

    // 1. Structural completeness walk
    unsigned char head[8] = {};
    const std::size_t headRead = std::fread(head, 1, sizeof(head), f);
    if (headRead != (sz < sizeof(head) ? static_cast<std::size_t>(sz) : sizeof(head))) {
        std::fclose(f);
        return ArtworkStatus::Deferred;
    }
    const steamgriddb::completeness::Container container = steamgriddb::completeness::sniff(head, headRead);
    const steamgriddb::completeness::Completeness comp = steamgriddb::completeness::structure(f, container, sz);

    if (comp == steamgriddb::completeness::Completeness::Truncated || comp == steamgriddb::completeness::Completeness::Malformed) {
        std::fclose(f);
        return ArtworkStatus::Invalid;
    }
    if (comp == steamgriddb::completeness::Completeness::Unknown) {
        std::fclose(f);
        return ArtworkStatus::Deferred;
    }

    // 2. Header probe with allocation refusal telemetry seam
    std::rewind(f);
    int width = 0, height = 0, channels = 0;
    const unsigned refusalsBefore = sampleAllocRefusals();
    const int stbiOk = stbi_info_from_file(f, &width, &height, &channels);
    const unsigned refusalsAfter = sampleAllocRefusals();
    std::fclose(f);

    if (refusalsAfter != refusalsBefore) {
        return ArtworkStatus::Deferred;
    }

    if (!stbiOk || width <= 0 || height <= 0) {
        return ArtworkStatus::Invalid;
    }

    const char* tag = (kind == ArtworkKind::Hero) ? "hero"
                    : (kind == ArtworkKind::Logo) ? "logo"
                    : (kind == ArtworkKind::Cover) ? "cover"
                    : (kind == ArtworkKind::Icon) ? "icon" : "artwork";

    if (!nxui::image::sizeAllowed(width, height, tag)) {
        return ArtworkStatus::Invalid;
    }

    return ArtworkStatus::Valid;
}

bool SteamGridDbManager::mutateMetadata(std::uint64_t titleId, const std::function<bool(nlohmann::json&)>& mutator) {
    std::lock_guard<std::mutex> lk(s_metadataFileMutex);
    return mutateMetadataLocked(titleId, mutator);
}

bool SteamGridDbManager::mutateMetadataIfGeneration(std::uint64_t titleId, std::uint64_t expectedGeneration,
                                                   const std::function<bool(nlohmann::json&)>& mutator,
                                                   bool advanceGeneration) {
    if (titleId == 0) return false;
    std::lock_guard<std::mutex> lk(s_metadataFileMutex);
    auto it = s_bindingGenerations.find(titleId);
    const std::uint64_t currentGen = (it != s_bindingGenerations.end()) ? it->second : 1ULL;
    if (expectedGeneration != 0 && currentGen != expectedGeneration) {
        return false;
    }
    if (s_metaRefusalHookFn && s_metaRefusalHookFn(titleId)) {
        return false;
    }
    if (advanceGeneration) {
        s_bindingGenerations[titleId] = currentGen + 1;
    }
    return mutateMetadataLocked(titleId, mutator);
}

void SteamGridDbManager::clearMetadata(std::uint64_t titleId) {
    if (titleId == 0) return;
    TitleGuard titleGuard(titleId);
    std::lock_guard<std::mutex> lk(s_metadataFileMutex);
    auto it = s_bindingGenerations.find(titleId);
    s_bindingGenerations[titleId] = (it != s_bindingGenerations.end()) ? it->second + 1 : 2ULL;
    std::error_code ec;
    std::filesystem::remove(titleDirectory(titleId) + "/metadata.json", ec);
    ec.clear();
    std::filesystem::remove(titleDirectory(titleId) + "/metadata.json.bak", ec);
}

std::uint64_t SteamGridDbManager::currentBindingGeneration(std::uint64_t titleId) {
    if (titleId == 0) return 0;
    std::lock_guard<std::mutex> lk(s_metadataFileMutex);
    auto it = s_bindingGenerations.find(titleId);
    if (it == s_bindingGenerations.end()) {
        s_bindingGenerations[titleId] = 1ULL;
        return 1ULL;
    }
    return it->second;
}

std::uint64_t SteamGridDbManager::advanceBindingGeneration(std::uint64_t titleId) {
    if (titleId == 0) return 0;
    TitleGuard titleGuard(titleId);
    std::lock_guard<std::mutex> lk(s_metadataFileMutex);
    auto it = s_bindingGenerations.find(titleId);
    std::uint64_t gen = (it != s_bindingGenerations.end()) ? it->second + 1 : 2ULL;
    s_bindingGenerations[titleId] = gen;
    return gen;
}

std::string SteamGridDbManager::extractSequelToken(const std::string& text) {
    SequelInfo info = extractSequelInfo(text);
    if (!info.numbers.empty()) return info.numbers.front();
    if (!info.specialToken.empty()) return info.specialToken;
    if (!info.yearToken.empty()) return info.yearToken;
    return "";
}

bool SteamGridDbManager::hasSequelMismatch(const std::string& requested, const std::string& candidate) {
    SequelInfo req = extractSequelInfo(requested);
    SequelInfo cand = extractSequelInfo(candidate);

    if (!req.numbers.empty() && !cand.numbers.empty()) {
        if (req.numbers != cand.numbers) {
            return true;
        }
    } else if (!req.numbers.empty() && cand.numbers.empty()) {
        if (req.numbers.size() != 1 || req.numbers[0] != "1") return true;
    } else if (req.numbers.empty() && !cand.numbers.empty()) {
        if (cand.numbers.size() != 1 || cand.numbers[0] != "1") return true;
    }

    if (!req.specialToken.empty() && !cand.specialToken.empty()) {
        if (req.specialToken != cand.specialToken) return true;
    } else if (!req.specialToken.empty() != !cand.specialToken.empty()) {
        return true;
    }

    if (!req.yearToken.empty() && !cand.yearToken.empty()) {
        if (req.yearToken != cand.yearToken) return true;
    }

    if (req.numbers.empty() && cand.numbers.empty()) {
        if (!req.yearToken.empty() && cand.yearToken.empty()) return true;
        if (req.yearToken.empty() && !cand.yearToken.empty()) return true;
    }

    return false;
}


std::string SteamGridDbManager::expandQueryAlias(const std::string& query) {
    const std::string cleaned = stripPackagingTags(query);
    const std::string norm = normalized(cleaned);
    static const std::unordered_map<std::string, std::string> kAliases = {
        {"gtav", "Grand Theft Auto V"},
        {"gta5", "Grand Theft Auto V"},
        {"gtaiv", "Grand Theft Auto IV"},
        {"gta4", "Grand Theft Auto IV"},
        {"gtasa", "Grand Theft Auto: San Andreas"},
        {"gtavc", "Grand Theft Auto: Vice City"},
        {"gtaiii", "Grand Theft Auto III"},
        {"gta3", "Grand Theft Auto III"},
        {"gta", "Grand Theft Auto"},
        {"forzahorizon1", "Forza Horizon"},
        {"callofduty4", "Call of Duty 4: Modern Warfare"},
        {"cod4", "Call of Duty 4: Modern Warfare"},
        {"simpsonshitrun", "The Simpsons: Hit & Run"},
        {"simpsonshitandrun", "The Simpsons: Hit & Run"},
        {"sm64render96", "Super Mario 64 Render96"},
        {"supermario64render96", "Super Mario 64 Render96"},
        {"needforspeedunderground2", "Need for Speed: Underground 2"},
        {"nfsu2", "Need for Speed: Underground 2"},
        {"shadowofthecolossus", "Shadow of the Colossus"},
        {"botw", "The Legend of Zelda: Breath of the Wild"},
        {"totk", "The Legend of Zelda: Tears of the Kingdom"},
        {"smb", "Super Mario Bros."},
        {"smw", "Super Mario World"},
        {"sm64", "Super Mario 64"},
        {"smo", "Super Mario Odyssey"},
        {"mk8", "Mario Kart 8"},
        {"mk8d", "Mario Kart 8 Deluxe"},
        {"gow", "God of War"},
        {"rdr2", "Red Dead Redemption 2"},
        {"rdr", "Red Dead Redemption"},
        {"re4", "Resident Evil 4"},
        {"re2", "Resident Evil 2"},
        {"re3", "Resident Evil 3"},
        {"re", "Resident Evil"},
        {"mgs", "Metal Gear Solid"},
        {"mgs3", "Metal Gear Solid 3"},
        {"ffvii", "Final Fantasy VII"},
        {"ff7", "Final Fantasy VII"},
        {"ffx", "Final Fantasy X"},
        {"ff10", "Final Fantasy X"},
        {"ff", "Final Fantasy"},
        {"pkmn", "Pokemon"},
        {"zelda", "The Legend of Zelda"},
        {"tf2", "Team Fortress 2"},
        {"csgo", "Counter-Strike: Global Offensive"},
        {"cs2", "Counter-Strike 2"},
        {"acnh", "Animal Crossing: New Horizons"},
        {"ssbu", "Super Smash Bros. Ultimate"}
    };
    auto it = kAliases.find(norm);
    if (it != kAliases.end()) return it->second;
    if (!cleaned.empty() && cleaned != query) return cleaned;
    return {};
}


SteamGridDbManager::~SteamGridDbManager() {
    cancelAndWait();
}

SteamGridDbManager::BrowseResult SteamGridDbManager::browse(
    const std::string& apiKey, std::uint64_t titleId, const std::string& title,
    const std::string& query, ArtworkKind kind, const std::string& fallbackQuery) {
    BrowseResult result;
    result.titleId = titleId;
    result.title = title;
    result.query = query.empty() ? title : query;
    result.kind = kind;
    result.bindingGeneration = currentBindingGeneration(titleId);
    if (titleId == 0 || result.query.empty() || kind == ArtworkKind::None) {
        result.error = "Invalid SteamGridDB search";
        return result;
    }

    const Backend backend = makeBackend(apiKey);
    try {
        const long long existingId = resolvedGameId(titleId, result.query);
        if (existingId > 0) {
            result.gameId = existingId;
            const auto images = listArtwork(backend, existingId, kind);
            const auto ranked = rankedImages(images, kind == ArtworkKind::Hero);
            constexpr std::size_t kMaxCandidates = 18;
            for (std::size_t i = 0; i < ranked.size() && result.candidates.size() < kMaxCandidates; ++i) {
                Candidate candidate;
                candidate.id = ranked[i]->value("id", 0LL);
                candidate.url = ranked[i]->value("url", std::string());
                candidate.thumbnailUrl = ranked[i]->value("thumb", candidate.url);
                candidate.width = ranked[i]->value("width", 0);
                candidate.height = ranked[i]->value("height", 0);
                candidate.gameId = existingId;
                candidate.matchScore = 1.0f;
                if (!candidate.url.empty()) {
                    result.candidates.push_back(std::move(candidate));
                }
            }
            if (!result.candidates.empty()) {
                result.success = true;
                return result;
            }
        }

        std::vector<std::string> searchQueries;
        const std::string alias = expandQueryAlias(result.query);
        if (!alias.empty() && alias != result.query) {
            searchQueries.push_back(alias);
        }
        searchQueries.push_back(result.query);
        if (!fallbackQuery.empty() && fallbackQuery != result.query && fallbackQuery != alias) {
            const std::string fbAlias = expandQueryAlias(fallbackQuery);
            if (!fbAlias.empty() && fbAlias != fallbackQuery) {
                searchQueries.push_back(fbAlias);
            }
            searchQueries.push_back(fallbackQuery);
        }

        nlohmann::json allGames = nlohmann::json::array();
        std::set<long long> seenGameIds;
        for (const auto& q : searchQueries) {
            try {
                const auto games = searchGames(backend, q);
                if (games.is_array()) {
                    for (const auto& g : games) {
                        if (!g.is_object() || !g.contains("id")) continue;
                        long long gid = g.at("id").get<long long>();
                        if (seenGameIds.insert(gid).second) {
                            allGames.push_back(g);
                        }
                    }
                }
            } catch (...) {
            }
            if (!allGames.empty()) break;
        }

        if (allGames.empty()) {
            throw std::runtime_error("No games found for '" + result.query + "'");
        }

        struct ScoredGame {
            long long id = 0;
            std::string name;
            float score = 0.f;
        };
        std::vector<ScoredGame> scored;
        const auto queryTokens = titleTokens(result.query);
        const auto aliasTokens = !alias.empty() ? titleTokens(alias) : std::set<std::string>{};

        for (const auto& g : allGames) {
            if (!g.is_object() || !g.contains("id")) continue;
            std::string gname = g.value("name", std::string());
            long long gid = g.at("id").get<long long>();
            float s = titleSimilarity(result.query, gname);
            if (!alias.empty()) {
                s = std::max(s, titleSimilarity(alias, gname));
            }
            const auto gTokens = titleTokens(gname);
            if (!queryTokens.empty() && !gTokens.empty()) {
                int matched = 0;
                for (const auto& qt : queryTokens) {
                    if (gTokens.count(qt)) ++matched;
                }
                if (matched == static_cast<int>(queryTokens.size())) {
                    s = std::max(s, 0.82f);
                }
            }
            if (!aliasTokens.empty() && !gTokens.empty()) {
                int matched = 0;
                for (const auto& at : aliasTokens) {
                    if (gTokens.count(at)) ++matched;
                }
                if (matched == static_cast<int>(aliasTokens.size())) {
                    s = std::max(s, 0.88f);
                }
            }
            if (g.value("verified", false) && s < 1.f) {
                s = std::min(1.f, s + 0.02f);
            }
            scored.push_back({gid, std::move(gname), s});
        }

        std::sort(scored.begin(), scored.end(), [](const ScoredGame& a, const ScoredGame& b) {
            return a.score > b.score;
        });

        constexpr std::size_t kMaxCandidates = 18;
        for (const auto& sg : scored) {
            if (result.candidates.size() >= kMaxCandidates) break;
            if (!result.candidates.empty() && sg.score < 0.35f) break;

            try {
                const auto images = listArtwork(backend, sg.id, kind);
                const auto ranked = rankedImages(images, kind == ArtworkKind::Hero);
                for (std::size_t i = 0; i < ranked.size() && result.candidates.size() < kMaxCandidates; ++i) {
                    Candidate candidate;
                    candidate.id = ranked[i]->value("id", 0LL);
                    candidate.url = ranked[i]->value("url", std::string());
                    candidate.thumbnailUrl = ranked[i]->value("thumb", candidate.url);
                    candidate.width = ranked[i]->value("width", 0);
                    candidate.height = ranked[i]->value("height", 0);
                    candidate.gameId = sg.id;
                    candidate.gameName = sg.name;
                    candidate.matchScore = sg.score;
                    if (!candidate.url.empty()) {
                        result.candidates.push_back(std::move(candidate));
                    }
                }
                if (result.gameId == 0) {
                    result.gameId = sg.id;
                    result.gameName = sg.name;
                    result.matchScore = sg.score;
                }
            } catch (...) {
            }
        }

        if (result.candidates.empty()) {
            throw std::runtime_error("No artwork available for '" + result.query + "'");
        }
        result.success = true;
    } catch (const std::exception& ex) {
        result.error = friendlySteamGridDbTransportError(ex.what() ? ex.what() : "");
        DebugLog::log("[steamgriddb] browse failed");
    }
    return result;
}

SteamGridDbManager::ApplyResult SteamGridDbManager::applyCandidate(
    const BrowseResult& browseResult, const Candidate& candidate,
    const ProgressCallback& onProgress) {
    ApplyResult result;
    result.titleId = browseResult.titleId;
    result.kind = browseResult.kind;
    try {
        const std::string destination = result.kind == ArtworkKind::Hero
            ? heroPath(result.titleId)
            : result.kind == ArtworkKind::Logo ? logoPath(result.titleId)
            : result.kind == ArtworkKind::Cover ? coverPath(result.titleId)
                                               : iconPath(result.titleId);
        std::error_code ec;
        if (result.kind == ArtworkKind::Cover)
            std::filesystem::create_directories("sdmc:/config/OmniLaunch/covers", ec);
        else
            std::filesystem::create_directories(titleDirectory(result.titleId), ec);
        if (result.kind == ArtworkKind::Hero)
            steamgriddb::artwork::remove(destination, 1280, 720);
        else if (result.kind == ArtworkKind::Logo)
            steamgriddb::artwork::remove(destination, 640, 180);
        if (onProgress) onProgress("Downloading artwork...", 0.02f);
        auto downloadProgress = [&](std::uint64_t downloaded, std::uint64_t total) {
            if (!onProgress) return;
            const float networkProgress = total > 0
                ? std::clamp(static_cast<float>(downloaded) / static_cast<float>(total), 0.f, 1.f)
                : 0.f;
            onProgress("Downloading artwork...", 0.02f + networkProgress * 0.68f);
        };
        static std::atomic<std::uint64_t> s_applySeq{0};
        const std::string tmpPath = destination + ".apply.tmp." + std::to_string(++s_applySeq);
        auto cleanupApplyStaging = [](const std::string& path) {
            std::error_code ec;
            std::filesystem::remove(path, ec);
            std::filesystem::remove(path + ".1280x720.rgba-cache", ec);
            std::filesystem::remove(path + ".640x360.rgba-cache", ec);
            std::filesystem::remove(path + ".640x180.rgba-cache", ec);
            std::filesystem::remove(path + ".384x192.rgba-cache", ec);
            std::filesystem::remove(path + ".512x512.rgba-cache", ec);
        };
        if (candidate.url.empty()
            || !saveBytes(tmpPath,
                          themeshop::http::getBytes(candidate.url, {}, downloadProgress))) {
            cleanupApplyStaging(tmpPath);
            throw std::runtime_error("Artwork download failed");
        }

        if (result.kind != ArtworkKind::Icon) {
            if (onProgress) onProgress("Preparing artwork cache...", 0.74f);
            if (!validateArtworkDecodable(tmpPath, result.kind)) {
                cleanupApplyStaging(tmpPath);
                throw std::runtime_error("Artwork decode failed");
            }
        }
        if (onProgress) onProgress("Saving artwork...", 0.96f);

        TitleGuard titleGuard(result.titleId);
        if (currentBindingGeneration(result.titleId) != browseResult.bindingGeneration) {
            cleanupApplyStaging(tmpPath);
            throw std::runtime_error("Artwork generation mismatch (superseded by newer selection)");
        }
        ArtworkPublicationBackup pub;
        if (!stageWithBackup(tmpPath, destination, pub)) {
            cleanupApplyStaging(tmpPath);
            throw std::runtime_error("Failed to commit artwork file");
        }

        const char* flag = result.kind == ArtworkKind::Hero ? "hero"
                         : result.kind == ArtworkKind::Logo ? "logo"
                         : result.kind == ArtworkKind::Cover ? "cover" : "icon";
        const char* idKey = result.kind == ArtworkKind::Hero ? "selectedHeroId"
                          : result.kind == ArtworkKind::Logo ? "selectedLogoId"
                          : result.kind == ArtworkKind::Cover ? "selectedCoverId"
                                                            : "selectedIconId";

        const long long effectiveGameId = candidate.gameId > 0 ? candidate.gameId : browseResult.gameId;
        const std::string effectiveGameName = !candidate.gameName.empty() ? candidate.gameName : browseResult.gameName;
        const float effectiveScore = candidate.matchScore > 0.f ? candidate.matchScore : browseResult.matchScore;

        const bool metaOk = mutateMetadataIfGeneration(result.titleId, browseResult.bindingGeneration, [&](nlohmann::json& meta) {
            meta["titleId"] = result.titleId;
            if (!browseResult.title.empty()) meta["title"] = browseResult.title;
            meta[flag] = true;
            meta[idKey] = candidate.id;
            if (result.kind == ArtworkKind::Logo) {
                meta["logoGameId"] = effectiveGameId;
            }

            // Purge legacy v3 bindings if version is being upgraded
            if (meta.contains("matcherVersion") && meta.value("matcherVersion", 0) < kMatcherVersion) {
                meta.erase("steamGridDbGameId");
                meta.erase("steamGridDbName");
                meta.erase("steamGridDbQuery");
            }

            // Only bind gameId if candidate is a legitimate SteamGridDB match (id < 9000000)
            if (effectiveGameId > 0 && candidate.id < 9000000LL && effectiveScore >= 0.35f) {
                meta["steamGridDbGameId"] = effectiveGameId;
                if (!effectiveGameName.empty()) meta["steamGridDbName"] = effectiveGameName;
                if (!browseResult.query.empty()) meta["steamGridDbQuery"] = browseResult.query;
                meta["matcherVersion"] = kMatcherVersion;
                meta["matchScore"] = effectiveScore;
            } else if (!meta.contains("matcherVersion") || meta.value("matcherVersion", 0) < kMatcherVersion) {
                meta["matcherVersion"] = kMatcherVersion;
            }
            return true;
        }, /*advanceGeneration=*/true);

        if (!metaOk) {
            std::string rbErr;
            if (!pub.rollback(&rbErr)) {
                throw std::runtime_error("Failed to commit metadata and rollback failed: " + rbErr);
            }
            throw std::runtime_error("Failed to commit artwork metadata");
        }
        result.success = true;
        try {
            pub.commit();
        } catch (...) {}
        cleanupApplyStaging(tmpPath);

        // Pre-warm cache for the published permanent destination:
        if (result.kind == ArtworkKind::Hero) {
            steamgriddb::artwork::remove(destination, 1280, 720);
            steamgriddb::artwork::prepare(destination, 1280, 720, true);
        } else if (result.kind == ArtworkKind::Logo) {
            steamgriddb::artwork::remove(destination, 640, 180);
            steamgriddb::artwork::prepare(destination, 640, 180, false);
        }

        result.message = std::string(result.kind == ArtworkKind::Hero ? "Hero"
                                   : result.kind == ArtworkKind::Logo ? "Logo"
                                   : result.kind == ArtworkKind::Cover ? "Cover" : "Icon")
                       + " applied";
        if (onProgress) onProgress(result.message, 1.f);
    } catch (const std::exception& ex) {
        result.message = ex.what();
        DebugLog::log("[steamgriddb] apply candidate failed: %s", ex.what());
    }
    return result;
}

void SteamGridDbManager::wait() {
    if (m_task.valid()) m_task.wait();
}

void SteamGridDbManager::cancelAndWait() {
    m_cancelRequested.store(true);
    wait();
}

std::string SteamGridDbManager::heroPath(std::uint64_t titleId) {
    return titleDirectory(titleId) + "/hero.img";
}

std::string SteamGridDbManager::logoPath(std::uint64_t titleId) {
    return titleDirectory(titleId) + "/logo.img";
}

std::string SteamGridDbManager::iconPath(std::uint64_t titleId) {
    return titleDirectory(titleId) + "/icon.img";
}

std::string SteamGridDbManager::coverPath(std::uint64_t titleId) {
    char hex[17];
    std::snprintf(hex, sizeof(hex), "%016llX", static_cast<unsigned long long>(titleId));
    return std::string("sdmc:/config/OmniLaunch/covers/") + hex + ".jpg";
}

bool SteamGridDbManager::hasArtwork(std::uint64_t titleId) {
    if (titleId == 0) return false;
    std::error_code ec;
    const std::string hero = heroPath(titleId);
    const std::string logo = logoPath(titleId);
    ec.clear();
    const auto heroSz = std::filesystem::file_size(hero, ec);
    const bool validHero = !ec && heroSz > 0 && heroSz != static_cast<std::uintmax_t>(-1);
    ec.clear();
    const auto logoSz = std::filesystem::file_size(logo, ec);
    const bool validLogo = !ec && logoSz > 0 && logoSz != static_cast<std::uintmax_t>(-1);
    const std::string cover = coverPath(titleId);
    ec.clear();
    const auto coverSz = std::filesystem::file_size(cover, ec);
    const bool validCover = !ec && coverSz > 0 && coverSz != static_cast<std::uintmax_t>(-1);
    return validHero || validLogo || validCover;
}

long long SteamGridDbManager::resolvedGameId(std::uint64_t titleId, const std::string& currentQuery) {
    if (titleId == 0) return 0;
    nlohmann::json metadata = readMetadata(titleId);
    if (metadata.empty() || metadata.value("matcherVersion", 0) != kMatcherVersion) return 0;
    const long long gameId = metadata.value("steamGridDbGameId", 0LL);
    if (gameId <= 0) return 0;
    if (gameId == 5256990LL) {
        // ID 5256990 is specifically the "Grand Theft Auto IV: San Andreas (mod)".
        // It must NEVER match the GTA IV application (titleId 0x05FEED3C1FEC3000ULL).
        if (titleId == 0x05FEED3C1FEC3000ULL) return 0;
        if (currentQuery.empty()) return 0;
        // Require explicit whole word "mod" in title tokens to accept 5256990
        const auto qTokens = titleTokens(currentQuery);
        if (!qTokens.count("mod")) {
            return 0;
        }
    }
    if (!currentQuery.empty()) {
        const std::string boundTitle = metadata.value("steamGridDbQuery", std::string());
        if (boundTitle.empty() || normalized(boundTitle) != normalized(currentQuery)) {
            return 0;
        }
    }
    return gameId;
}

void SteamGridDbManager::setResolvedGameId(std::uint64_t titleId, long long gameId, const std::string& gameName, const std::string& query) {
    if (titleId == 0 || gameId <= 0) return;
    TitleGuard titleGuard(titleId);
    std::lock_guard<std::mutex> lk(s_metadataFileMutex);
    auto it = s_bindingGenerations.find(titleId);
    s_bindingGenerations[titleId] = (it != s_bindingGenerations.end()) ? it->second + 1 : 2ULL;
    mutateMetadataLocked(titleId, [&](nlohmann::json& metadata) {
        metadata["titleId"] = titleId;
        metadata["steamGridDbGameId"] = gameId;
        if (!gameName.empty()) metadata["steamGridDbName"] = gameName;
        if (!query.empty()) metadata["steamGridDbQuery"] = query;
        metadata["matcherVersion"] = kMatcherVersion;
        return true;
    });
}

bool SteamGridDbManager::setResolvedGameIdIfGeneration(std::uint64_t titleId, std::uint64_t expectedGeneration,
                                                     long long gameId, const std::string& gameName, const std::string& query) {
    if (titleId == 0 || gameId <= 0) return false;
    std::lock_guard<std::mutex> lk(s_metadataFileMutex);
    auto it = s_bindingGenerations.find(titleId);
    const std::uint64_t currentGen = (it != s_bindingGenerations.end()) ? it->second : 1ULL;
    if (expectedGeneration != 0 && currentGen != expectedGeneration) {
        return false;
    }
    return mutateMetadataLocked(titleId, [&](nlohmann::json& metadata) {
        metadata["titleId"] = titleId;
        metadata["steamGridDbGameId"] = gameId;
        if (!gameName.empty()) metadata["steamGridDbName"] = gameName;
        if (!query.empty()) metadata["steamGridDbQuery"] = query;
        metadata["matcherVersion"] = kMatcherVersion;
        return true;
    });
}

bool SteamGridDbManager::isPhysicalImageValid(const std::string& path, ArtworkKind kind) {
    return probeArtwork(path, kind) == ArtworkStatus::Valid;
}

bool SteamGridDbManager::isLogoMetadataCompatible(std::uint64_t titleId, long long canonicalGameId,
                                                 const nlohmann::json& meta) {
    if (meta.empty()) {
        return true;
    }
    const long long targetGameId = canonicalGameId > 0 ? canonicalGameId : meta.value("steamGridDbGameId", 0LL);
    if (titleId == 0x05FEED3C1FEC3000ULL || targetGameId == 1361LL) {
        if (meta.value("selectedLogoId", 0LL) == 1577LL) {
            return false;
        }
    }
    if (targetGameId > 0 && meta.contains("logoGameId")) {
        const long long lGid = meta.value("logoGameId", 0LL);
        if (lGid > 0 && lGid != targetGameId) {
            return false;
        }
    }
    return true;
}

bool SteamGridDbManager::isCategoryManual(std::uint64_t titleId, ArtworkKind kind) {
    if (titleId == 0) return false;

    // Check custom artwork in game_art store (Dossier / manual cover / background)
    if (kind == ArtworkKind::Cover || kind == ArtworkKind::Hero) {
        char hexUpper[17], hexLower[17];
        std::snprintf(hexUpper, sizeof(hexUpper), "%016llX", static_cast<unsigned long long>(titleId));
        std::snprintf(hexLower, sizeof(hexLower), "%016llx", static_cast<unsigned long long>(titleId));
        std::error_code ec;
        static const char* const kExts[] = {".png", ".jpg", ".jpeg"};
        for (const char* ext : kExts) {
            for (const char* id : {hexUpper, hexLower}) {
                if (kind == ArtworkKind::Cover) {
                    const std::string p = std::string("sdmc:/config/OmniLaunch/game_art/") + id + "/cover" + ext;
                    if (std::filesystem::is_regular_file(p, ec) && std::filesystem::file_size(p, ec) > 0) return true;
                } else if (kind == ArtworkKind::Hero) {
                    const std::string p = std::string("sdmc:/config/OmniLaunch/game_art/") + id + "/background" + ext;
                    if (std::filesystem::is_regular_file(p, ec) && std::filesystem::file_size(p, ec) > 0) return true;
                }
            }
        }
    }

    nlohmann::json meta = readMetadata(titleId);
    if (meta.empty()) return false;
    if (kind == ArtworkKind::Hero && (meta.contains("selectedHeroId") || meta.contains("selectedHeroIndex"))) return true;
    if (kind == ArtworkKind::Cover && (meta.contains("selectedCoverId") || meta.contains("selectedCoverIndex"))) return true;
    if (kind == ArtworkKind::Icon && (meta.contains("selectedIconId") || meta.contains("selectedIconIndex"))) return true;
    if (kind == ArtworkKind::Logo && (meta.contains("selectedLogoId") || meta.contains("selectedLogoIndex"))) {
        return isLogoMetadataCompatible(titleId, 0, meta);
    }
    return false;
}

bool SteamGridDbManager::isLogoValidForGame(std::uint64_t titleId, long long canonicalGameId) {
    if (titleId == 0) return false;
    const std::string logo = logoPath(titleId);
    if (probeArtwork(logo, ArtworkKind::Logo) != ArtworkStatus::Valid) {
        return false;
    }
    nlohmann::json meta = readMetadata(titleId);
    return isLogoMetadataCompatible(titleId, canonicalGameId, meta);
}

bool SteamGridDbManager::hasValidLogo(std::uint64_t titleId, long long canonicalGameId) {
    return isLogoValidForGame(titleId, canonicalGameId);
}

std::string SteamGridDbManager::validLogoPath(std::uint64_t titleId) {
    if (titleId == 0) return {};
    const long long canonicalGameId = resolvedGameId(titleId);
    if (!isLogoValidForGame(titleId, canonicalGameId)) return {};
    return logoPath(titleId);
}

void SteamGridDbManager::clearResolvedGameId(std::uint64_t titleId) {
    if (titleId == 0) return;
    TitleGuard titleGuard(titleId);
    std::lock_guard<std::mutex> lk(s_metadataFileMutex);
    auto it = s_bindingGenerations.find(titleId);
    s_bindingGenerations[titleId] = (it != s_bindingGenerations.end()) ? it->second + 1 : 2ULL;
    mutateMetadataLocked(titleId, [&](nlohmann::json& metadata) {
        metadata.erase("steamGridDbGameId");
        metadata.erase("steamGridDbName");
        metadata.erase("steamGridDbQuery");
        return true;
    });
}

bool SteamGridDbManager::start(const std::string& apiKey,
                               const std::vector<AppEntry>& apps,
                               const std::string& language,
                               ScrapeScope scope,
                               std::function<bool(std::uint64_t)> isPortPredicate) {
    if (apps.empty() || m_running.exchange(true)) return false;
    if (m_task.valid()) m_task.get();
    m_cancelRequested.store(false);
    m_language = language;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const std::uint64_t nextRevision = m_status.revision + 1;
        m_status = {};
        m_status.running = true;
        m_status.total = static_cast<int>(apps.size());
        m_status.message = "Starting SteamGridDB scan...";
        m_status.progress01 = 0.f;
        m_status.revision = nextRevision;
    }
    // The search title travels inside `apps`; the binding generation that it
    // belongs to is captured here, at submission. A later edit of the port's
    // search title or platform advances the generation, so the worker can tell
    // that the inputs it holds were superseded before it searches with them.
    std::unordered_map<std::uint64_t, std::uint64_t> submittedGenerations;
    submittedGenerations.reserve(apps.size());
    for (const auto& app : apps) {
        if (app.titleId != 0)
            submittedGenerations[app.titleId] = currentBindingGeneration(app.titleId);
    }
    m_task = std::async(std::launch::async,
                        [this, apiKey, apps, language, scope, isPortPredicate,
                         submittedGenerations]() mutable {
                            scrape(std::move(apiKey), std::move(apps), language, scope, isPortPredicate,
                                   std::move(submittedGenerations));
                        });
    return true;
}

bool SteamGridDbManager::startSelectNext(const std::string& apiKey,
                                         std::uint64_t titleId,
                                         const std::string& title,
                                         ArtworkKind kind, int direction) {
    if (titleId == 0 || title.empty() || kind == ArtworkKind::None
        || m_running.exchange(true))
        return false;
    if (m_task.valid()) m_task.get();
    m_cancelRequested.store(false);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const std::uint64_t nextRevision = m_status.revision + 1;
        m_status = {};
        m_status.running = true;
        m_status.total = 1;
        m_status.currentTitle = title;
        m_status.message = "Loading SteamGridDB choices...";
        m_status.progress01 = 0.f;
        m_status.selectedKind = kind;
        m_status.revision = nextRevision;
    }
    m_task = std::async(std::launch::async,
                        [this, apiKey, titleId, title, kind, direction]() mutable {
                            selectNext(std::move(apiKey), titleId, std::move(title), kind,
                                       direction < 0 ? -1 : 1);
                        });
    return true;
}

void SteamGridDbManager::selectNext(std::string apiKey, std::uint64_t titleId,
                                    std::string title, ArtworkKind kind, int direction) {
    const Backend backend = makeBackend(apiKey);
    const std::uint64_t expectedGen = currentBindingGeneration(titleId);
    bool saved = false;
    bool committed = false;
    int selectedIndex = -1;
    int selectionCount = 0;
    std::string message;
    try {
        nlohmann::json metadata = readMetadata(titleId);
        long long gameId = metadata.value("steamGridDbGameId", 0LL);
        std::string matchedName = metadata.value("steamGridDbName", std::string());
        float matchScore = metadata.value("matchScore", 0.f);
        if (gameId <= 0 || metadata.value("matcherVersion", 0) != kMatcherVersion) {
            auto games = searchGames(backend, title);
            std::string closest;
            bool ambiguous = false;
            const auto* game = chooseGame(games, title, matchScore, closest, ambiguous);
            if (!game) {
                const std::string alias = expandQueryAlias(title);
                if (!alias.empty() && alias != title) {
                    try {
                        games = searchGames(backend, alias);
                        game = chooseGame(games, alias, matchScore, closest, ambiguous);
                    } catch (...) {
                    }
                }
            }
            if (!game) throw std::runtime_error("No sufficiently close game match");
            gameId = game->at("id").get<long long>();
            matchedName = game->value("name", title);
        }

        const char* key = kind == ArtworkKind::Hero ? "selectedHeroIndex"
                        : kind == ArtworkKind::Logo ? "selectedLogoIndex"
                                                   : "selectedIconIndex";
        const char* flag = kind == ArtworkKind::Hero ? "hero"
                         : kind == ArtworkKind::Logo ? "logo" : "icon";
        const std::string destination = kind == ArtworkKind::Hero ? heroPath(titleId)
                                      : kind == ArtworkKind::Logo ? logoPath(titleId)
                                                                 : iconPath(titleId);
        const auto images = listArtwork(backend, gameId, kind);
        const auto ranked = rankedImages(images, kind == ArtworkKind::Hero);
        selectionCount = static_cast<int>(ranked.size());
        if (ranked.empty()) throw std::runtime_error("No artwork available");
        std::error_code existingEc;
        const bool hasCurrent = metadata.value(flag, false)
            && std::filesystem::exists(destination, existingEc);
        const int currentIndex = hasCurrent ? metadata.value(key, 0)
                                           : (direction > 0 ? -1 : 0);
        selectedIndex = (currentIndex + direction + selectionCount) % selectionCount;
        const std::string imageUrl = ranked[(size_t)selectedIndex]->value("url", std::string());
        std::error_code ec;
        std::filesystem::create_directories(titleDirectory(titleId), ec);
        if (kind == ArtworkKind::Hero)
            steamgriddb::artwork::remove(destination, 1280, 720);
        else if (kind == ArtworkKind::Logo)
            steamgriddb::artwork::remove(destination, 640, 180);
        static std::atomic<std::uint64_t> s_selectSeq{0};
        const std::string tmpPath = destination + ".select.tmp." + std::to_string(++s_selectSeq);
        auto cleanupSelectStaging = [](const std::string& path) {
            std::error_code ec;
            std::filesystem::remove(path, ec);
            std::filesystem::remove(path + ".1280x720.rgba-cache", ec);
            std::filesystem::remove(path + ".640x360.rgba-cache", ec);
            std::filesystem::remove(path + ".640x180.rgba-cache", ec);
            std::filesystem::remove(path + ".384x192.rgba-cache", ec);
            std::filesystem::remove(path + ".512x512.rgba-cache", ec);
        };
        saved = !imageUrl.empty() && saveBytes(tmpPath, themeshop::http::getBytes(imageUrl));
        if (!saved) {
            cleanupSelectStaging(tmpPath);
            throw std::runtime_error("Artwork download failed");
        }
        // Full pixel decode validation without writing temporary disk caches
        if (!validateArtworkDecodable(tmpPath, kind)) {
            cleanupSelectStaging(tmpPath);
            throw std::runtime_error("Artwork validation failed");
        }
        TitleGuard titleGuard(titleId);
        if (currentBindingGeneration(titleId) != expectedGen) {
            cleanupSelectStaging(tmpPath);
            throw std::runtime_error("Artwork generation mismatch in selectNext");
        }
        ArtworkPublicationBackup pub;
        if (!stageWithBackup(tmpPath, destination, pub)) {
            cleanupSelectStaging(tmpPath);
            throw std::runtime_error("Failed to commit artwork file");
        }

        const bool metaOk = mutateMetadataIfGeneration(titleId, expectedGen, [&](nlohmann::json& meta) {
            meta["titleId"] = titleId;
            meta["title"] = title;
            meta[key] = selectedIndex;
            meta[flag] = true;

            if (meta.contains("matcherVersion") && meta.value("matcherVersion", 0) < kMatcherVersion) {
                meta.erase("steamGridDbGameId");
                meta.erase("steamGridDbName");
                meta.erase("steamGridDbQuery");
            }

            if (gameId > 0 && matchScore >= 0.35f) {
                meta["steamGridDbGameId"] = gameId;
                if (!matchedName.empty()) meta["steamGridDbName"] = matchedName;
                meta["steamGridDbQuery"] = title;
                meta["matcherVersion"] = kMatcherVersion;
                meta["matchScore"] = matchScore;
            } else if (!meta.contains("matcherVersion") || meta.value("matcherVersion", 0) < kMatcherVersion) {
                meta["matcherVersion"] = kMatcherVersion;
            }
            return true;
        }, /*advanceGeneration=*/true);

        if (!metaOk) {
            std::string rbErr;
            if (!pub.rollback(&rbErr)) {
                throw std::runtime_error("Failed to commit metadata and rollback failed: " + rbErr);
            }
            cleanupSelectStaging(tmpPath);
            throw std::runtime_error("Failed to commit artwork metadata in selectNext");
        }
        committed = true; // Metadata committed successfully
        try {
            pub.commit();
        } catch (...) {}
        cleanupSelectStaging(tmpPath);

        // Pre-warm cache for the published permanent destination:
        if (kind == ArtworkKind::Hero) {
            steamgriddb::artwork::remove(destination, 1280, 720);
            steamgriddb::artwork::prepare(destination, 1280, 720, true);
        } else if (kind == ArtworkKind::Logo) {
            steamgriddb::artwork::remove(destination, 640, 180);
            steamgriddb::artwork::prepare(destination, 640, 180, false);
        }
        message = std::string(kind == ArtworkKind::Hero ? "Hero" :
                              kind == ArtworkKind::Logo ? "Logo" : "Icon")
                + " " + std::to_string(selectedIndex + 1) + "/"
                + std::to_string(selectionCount) + " applied";
    } catch (const std::exception& ex) {
        message = ex.what();
        DebugLog::log("[steamgriddb] manual selection '%s' failed: %s",
                      title.c_str(), ex.what());
    }

    updateStatus([&](Status& status) {
        status.running = false;
        status.finished = true;
        status.completed = 1;
        status.matched = committed ? 1 : 0;
        status.failed = committed ? 0 : 1;
        status.currentTitle.clear();
        status.message = message;
        status.lastCompletedTitleId = titleId;
        status.selectedKind = kind;
        status.selectedIndex = selectedIndex;
        status.selectionCount = selectionCount;
        status.progress01 = 1.f;
    });
    m_running.store(false);
}

SteamGridDbManager::Status SteamGridDbManager::status() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_status;
}

void SteamGridDbManager::updateStatus(const std::function<void(Status&)>& change) {
    std::lock_guard<std::mutex> lock(m_mutex);
    change(m_status);
    ++m_status.revision;
}

void SteamGridDbManager::scrape(std::string apiKey, std::vector<AppEntry> apps, std::string language,
                                ScrapeScope scope,
                                std::function<bool(std::uint64_t)> isPortPredicate,
                                std::unordered_map<std::uint64_t, std::uint64_t> submittedGenerations) {
    (void)scope;
    const Backend backend = makeBackend(apiKey);

    std::error_code ec;
    std::filesystem::create_directories(kCacheRoot, ec);
    std::filesystem::create_directories("sdmc:/config/OmniLaunch/covers", ec);

    // A service-level rejection (authentication, rate limit) says nothing about any
    // one game. It must neither be recorded as "no artwork" for that game nor be
    // repeated for every remaining title: the first one ends the scan, the title
    // is counted as deferred (rescan later) and nothing negative is persisted.
    bool serviceStop = false;
    std::string serviceStopReason;
    auto noteServiceFailure = [&](const std::exception& ex) {
        const metadata::Classified cls = metadata::classify(ex);
        if (cls.kind == metadata::Failure::AuthRejected || cls.kind == metadata::Failure::RateLimited) {
            serviceStop = true;
            serviceStopReason = cls.kind == metadata::Failure::AuthRejected
                ? "artwork service rejected authorisation"
                : "artwork service is rate limiting";
            DebugLog::log("[steamgriddb] stopping scan: %s (%s)", serviceStopReason.c_str(), ex.what());
        }
    };

    for (const auto& app : apps) {
        if (m_cancelRequested.load() || serviceStop) break;
        if (!app.isApplication() || app.titleId == 0) {
            updateStatus([](Status& s) {
                ++s.completed;
                s.progress01 = s.total > 0
                    ? static_cast<float>(s.completed) / static_cast<float>(s.total) : 1.f;
            });
            continue;
        }

        // Eligibility gate (BLOCKER C & M1)
        const bool isNative = isNativeApplicationId(app.titleId);
        const bool isPort = isPortPredicate ? isPortPredicate(app.titleId) : false;
        if (!isNative && !isPort) {
            // Unmarked homebrews and forwarders are strictly ineligible for automatic scraping
            updateStatus([](Status& s) {
                ++s.completed;
                s.progress01 = s.total > 0
                    ? static_cast<float>(s.completed) / static_cast<float>(s.total) : 1.f;
            });
            continue;
        }

        updateStatus([&](Status& s) {
            s.currentTitle = app.title;
            s.message = "Searching " + app.title;
            s.progress01 = s.total > 0
                ? static_cast<float>(s.completed) / static_cast<float>(s.total) : 0.f;
        });

        // The generation the submitted inputs (search title, platform) belong to.
        // A title that was not captured at submission falls back to the current one.
        const std::uint64_t currentAtStart = currentBindingGeneration(app.titleId);
        const auto submitted = submittedGenerations.find(app.titleId);
        const std::uint64_t expectedGen =
            submitted != submittedGenerations.end() ? submitted->second : currentAtStart;
        if (currentAtStart != expectedGen) {
            // The port was edited after this batch was submitted: its search title
            // is stale. Searching with it would bind the old query to the new
            // generation. Count it as deferred; a later request carries fresh inputs.
            DebugLog::log("[steamgriddb] skipped tid=%016llX reason=inputs-superseded",
                          static_cast<unsigned long long>(app.titleId));
            updateStatus([](Status& s) {
                ++s.completed;
                ++s.deferred;
                s.progress01 = s.total > 0
                    ? static_cast<float>(s.completed) / static_cast<float>(s.total) : 1.f;
            });
            continue;
        }
        bool matched = false;

        static std::atomic<std::uint64_t> s_scrapeSeq{0};
        auto cleanupAppStaging = [](std::uint64_t tid) {
            auto cleanDest = [](const std::string& destination) {
                std::error_code ec;
                const std::filesystem::path dir = std::filesystem::path(destination).parent_path();
                const std::string fname = std::filesystem::path(destination).filename().string();
                if (std::filesystem::is_directory(dir, ec)) {
                    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
                        const std::string n = entry.path().filename().string();
                        if (n.rfind(fname + ".scrape.", 0) == 0) {
                            std::error_code remEc;
                            std::filesystem::remove(entry.path(), remEc);
                        }
                    }
                }
            };
            cleanDest(heroPath(tid));
            cleanDest(logoPath(tid));
            cleanDest(coverPath(tid));
            cleanDest(iconPath(tid));
        };
        cleanupAppStaging(app.titleId);

        // Single authoritative physical probe per category
        const ArtworkStatus heroSt = probeArtwork(heroPath(app.titleId), ArtworkKind::Hero);
        const ArtworkStatus logoSt = probeArtwork(logoPath(app.titleId), ArtworkKind::Logo);
        const ArtworkStatus coverSt = probeArtwork(coverPath(app.titleId), ArtworkKind::Cover);
        const ArtworkStatus iconSt = probeArtwork(iconPath(app.titleId), ArtworkKind::Icon);

        const bool heroManual = isCategoryManual(app.titleId, ArtworkKind::Hero);
        const bool logoManual = isCategoryManual(app.titleId, ArtworkKind::Logo);
        const bool coverManual = isCategoryManual(app.titleId, ArtworkKind::Cover);
        const bool iconManual = isCategoryManual(app.titleId, ArtworkKind::Icon);

        // Deferred state NEVER authorizes scrape, overwrite, or delete
        const bool heroDeferred = (heroSt == ArtworkStatus::Deferred);
        const bool logoDeferred = (logoSt == ArtworkStatus::Deferred);
        const bool coverDeferred = (coverSt == ArtworkStatus::Deferred);
        const bool iconDeferred = (iconSt == ArtworkStatus::Deferred);

        // Determine which categories need to be scraped
        bool needHero = false;
        if (!heroDeferred && !heroManual) {
            needHero = (heroSt != ArtworkStatus::Valid);
        }

        bool needLogo = false;
        if (!logoDeferred && !logoManual && !backend.proxy) {
            if (logoSt == ArtworkStatus::Valid) {
                nlohmann::json meta = readMetadata(app.titleId);
                const long long existingGameId = meta.value("steamGridDbGameId", 0LL);
                needLogo = !isLogoMetadataCompatible(app.titleId, existingGameId, meta);
            } else {
                needLogo = true;
            }
        }

        bool needCover = false;
        if (!coverDeferred && !coverManual) {
            needCover = (coverSt != ArtworkStatus::Valid);
        }

        bool needIcon = false;
        if (!iconDeferred && !iconManual && !backend.proxy) {
            needIcon = (iconSt != ArtworkStatus::Valid);
        }

        const bool hasDeferredCategory = (heroDeferred || logoDeferred || coverDeferred || iconDeferred);

        // If all artwork is already satisfied or deferred, skip without any filesystem mutation
        if (!needHero && !needLogo && !needCover && !needIcon) {
            updateStatus([hasDeferredCategory](Status& s) {
                ++s.completed;
                if (hasDeferredCategory) ++s.deferred;
                else ++s.matched;
                s.progress01 = s.total > 0
                    ? static_cast<float>(s.completed) / static_cast<float>(s.total) : 1.f;
            });
            continue;
        }

        try {
            // Re-use existing binding if already present (BLOCKER B2)
            const long long existingGameId = resolvedGameId(app.titleId, "");
            const bool hasValidBinding = (existingGameId > 0);
            long long gameId = existingGameId;
            std::string gameName = app.title;
            float matchScore = 1.0f;

            // Preferred search title: for ports, check searchTitle (H3)
            std::string searchTitle = app.steamGridDbTitle(language);

            if (!hasValidBinding) {
                const std::string fallbackTitle = app.steamGridDbFallbackTitle(language);
                auto games = searchGames(backend, searchTitle);
                std::string closest;
                bool ambiguous = false;
                const auto* game = chooseGame(games, searchTitle, matchScore, closest, ambiguous);
                if (!game) {
                    const std::string alias = expandQueryAlias(searchTitle);
                    if (!alias.empty() && alias != searchTitle) {
                        try {
                            games = searchGames(backend, alias);
                            game = chooseGame(games, alias, matchScore, closest, ambiguous);
                        } catch (...) {}
                    }
                }
                if (!game && !fallbackTitle.empty() && fallbackTitle != searchTitle) {
                    try {
                        games = searchGames(backend, fallbackTitle);
                        game = chooseGame(games, fallbackTitle, matchScore, closest, ambiguous);
                        if (!game) {
                            const std::string fbAlias = expandQueryAlias(fallbackTitle);
                            if (!fbAlias.empty() && fbAlias != fallbackTitle) {
                                games = searchGames(backend, fbAlias);
                                game = chooseGame(games, fbAlias, matchScore, closest, ambiguous);
                            }
                        }
                    } catch (...) {}
                }
                if (!game) {
                    DebugLog::log("[steamgriddb] display='%s' search='%s' rejected candidates=%d closest='%s' score=%.2f ambiguous=%d",
                                  app.title.c_str(), searchTitle.c_str(),
                                  games.is_array() ? static_cast<int>(games.size()) : 0,
                                  closest.empty() ? "none" : closest.c_str(), matchScore,
                                  ambiguous ? 1 : 0);
                    throw std::runtime_error("No sufficiently close game match");
                }
                gameId = game->at("id").get<long long>();
                gameName = game->value("name", app.title);
                DebugLog::log("[steamgriddb] display='%s' search='%s' matched '%s' score=%.2f id=%lld",
                              app.title.c_str(), searchTitle.c_str(), gameName.c_str(), matchScore, gameId);
            }

            const std::string dir = titleDirectory(app.titleId);
            std::filesystem::create_directories(dir, ec);

            struct StagedCommit {
                std::string staged;
                std::string destination;
                ArtworkKind kind;
            };
            std::vector<StagedCommit> stagedCommits;

            auto fetchArtwork = [&](const char* label,
                                    bool portrait,
                                    ArtworkKind kind,
                                    const std::string& destination,
                                    float phaseStart, float phaseSpan) {
                if (m_cancelRequested.load() || serviceStop) return false;
                try {
                    const auto images = listArtwork(backend, gameId, kind);
                    const auto ranked = rankedImages(images, !portrait);
                    bool saved = false;
                    const std::string tmpPath = destination + ".scrape.tmp." + std::to_string(++s_scrapeSeq);
                    const std::string stagedPath = destination + ".scrape.staged." + std::to_string(++s_scrapeSeq);
                    auto cleanupStagedAndCaches = [](const std::string& path) {
                        std::error_code ec;
                        std::filesystem::remove(path, ec);
                        std::filesystem::remove(path + ".1280x720.rgba-cache", ec);
                        std::filesystem::remove(path + ".640x360.rgba-cache", ec);
                        std::filesystem::remove(path + ".640x180.rgba-cache", ec);
                        std::filesystem::remove(path + ".384x192.rgba-cache", ec);
                        std::filesystem::remove(path + ".512x512.rgba-cache", ec);
                    };
                    cleanupStagedAndCaches(tmpPath);
                    cleanupStagedAndCaches(stagedPath);

                    for (const auto* cand : ranked) {
                        if (m_cancelRequested.load() || serviceStop) break;
                        const std::string url = cand->value("url", std::string());
                        if (url.empty()) continue;
                        const int reportedW = cand->value("width", 0);
                        const int reportedH = cand->value("height", 0);
                        if (url.empty()) continue;
                        if (reportedW > 0 && reportedH > 0 && !nxui::image::sizeAllowed(reportedW, reportedH, "scrape_candidate"))
                            continue;

                        auto networkProgress = [&](std::uint64_t downloaded, std::uint64_t total) {
                            const float fraction = total > 0
                                ? std::clamp(static_cast<float>(downloaded)
                                             / static_cast<float>(total), 0.f, 1.f)
                                : 0.f;
                            updateStatus([&](Status& s) {
                                s.message = "Downloading artwork for " + app.title;
                                s.progress01 = s.total > 0
                                    ? (static_cast<float>(s.completed)
                                       + phaseStart + phaseSpan * fraction)
                                        / static_cast<float>(s.total)
                                    : 0.f;
                            });
                        };

                        if (!saveBytes(tmpPath, themeshop::http::getBytes(url, {}, networkProgress))) {
                            cleanupStagedAndCaches(tmpPath);
                            continue;
                        }

                        if (probeArtwork(tmpPath, kind) != ArtworkStatus::Valid) {
                            cleanupStagedAndCaches(tmpPath);
                            continue;
                        }

                        if (kind != ArtworkKind::Icon) {
                            updateStatus([&](Status& s) {
                                s.message = "Preparing artwork for " + app.title;
                                s.progress01 = s.total > 0
                                    ? (static_cast<float>(s.completed) + phaseStart + phaseSpan)
                                        / static_cast<float>(s.total)
                                    : 0.f;
                            });
                            if (!prepareArtwork(kind, tmpPath)) {
                                cleanupStagedAndCaches(tmpPath);
                                continue;
                            }
                        }

                        std::error_code renEc;
                        std::filesystem::rename(tmpPath, stagedPath, renEc);
                        if (!renEc) {
                            stagedCommits.push_back({stagedPath, destination, kind});
                            saved = true;
                            break;
                        }
                        cleanupStagedAndCaches(tmpPath);
                    }
                    cleanupStagedAndCaches(tmpPath);
                    DebugLog::log("[steamgriddb] '%s' %s candidates=%d saved=%d",
                                  app.title.c_str(), label,
                                  images.is_array() ? static_cast<int>(images.size()) : 0,
                                  saved ? 1 : 0);
                    return saved;
                } catch (const std::exception& ex) {
                    noteServiceFailure(ex);
                    DebugLog::log("[steamgriddb] '%s' %s failed: %s",
                                  app.title.c_str(), label, ex.what());
                    return false;
                }
            };

            bool newLogoDownloaded = false;
            const bool heroOk = (heroSt == ArtworkStatus::Valid) ? true : (needHero ? fetchArtwork("heroes", false, ArtworkKind::Hero, heroPath(app.titleId), 0.10f, 0.25f) : false);
            const bool logoOk = (logoSt == ArtworkStatus::Valid && !needLogo) ? true : (needLogo ? (newLogoDownloaded = fetchArtwork("logos", false, ArtworkKind::Logo, logoPath(app.titleId), 0.35f, 0.25f)) : false);
            const bool coverOk = (coverSt == ArtworkStatus::Valid) ? true : (needCover ? fetchArtwork("grids", true, ArtworkKind::Cover, coverPath(app.titleId), 0.60f, 0.20f) : false);
            const bool iconOk = (iconSt == ArtworkStatus::Valid) ? true : (needIcon ? fetchArtwork("icons", false, ArtworkKind::Icon, iconPath(app.titleId), 0.80f, 0.18f) : false);
            matched = heroOk || logoOk || coverOk || iconOk;

            // Atomic validation & commit under TitleGuard
            {
                TitleGuard titleGuard(app.titleId);
                const bool stillPort = isPortPredicate ? isPortPredicate(app.titleId) : false;
                const std::uint64_t currentGen = currentBindingGeneration(app.titleId);

                if ((!isNative && !stillPort) || (currentGen != expectedGen)) {
                    cleanupAppStaging(app.titleId);
                } else {
                    bool heroCommitted = false;
                    bool logoCommitted = false;
                    bool coverCommitted = false;
                    bool iconCommitted = false;

                    for (const auto& item : stagedCommits) {
                        const std::string& staged = item.staged;
                        const std::string& destination = item.destination;
                        const ArtworkKind itemKind = item.kind;

                        // Manual priority: user choice takes precedence over background scrape
                        if (isCategoryManual(app.titleId, itemKind)) {
                            std::error_code renEc;
                            std::filesystem::remove(staged, renEc);
                            continue;
                        }

                        // Recheck destination: Deferred destination must NEVER be overwritten
                        const ArtworkStatus destSt = probeArtwork(destination, itemKind);
                        if (destSt == ArtworkStatus::Deferred) {
                            std::error_code renEc;
                            std::filesystem::remove(staged, renEc);
                            continue;
                        }

                        if (stageAndRename(staged, destination)) {
                            if (destination == heroPath(app.titleId)) heroCommitted = true;
                            else if (destination == logoPath(app.titleId)) logoCommitted = true;
                            else if (destination == coverPath(app.titleId)) coverCommitted = true;
                            else if (destination == iconPath(app.titleId)) iconCommitted = true;
                        }
                    }

                    mutateMetadata(app.titleId, [&](nlohmann::json& metadata) {
                        metadata["titleId"] = app.titleId;
                        metadata["title"] = app.title;
                        metadata["searchTitle"] = searchTitle;
                        if (!hasValidBinding) {
                            metadata["steamGridDbGameId"] = gameId;
                            if (!gameName.empty()) metadata["steamGridDbName"] = gameName;
                            metadata["steamGridDbQuery"] = searchTitle;
                            metadata["matchScore"] = matchScore;
                        }
                        metadata["matcherVersion"] = kMatcherVersion;
                        if (heroCommitted || heroSt == ArtworkStatus::Valid) metadata["hero"] = true;
                        if (logoCommitted || (logoSt == ArtworkStatus::Valid && !needLogo)) {
                            metadata["logo"] = true;
                            if (logoCommitted) {
                                metadata["logoGameId"] = gameId;
                                metadata.erase("selectedLogoId");
                            }
                        }
                        if (coverCommitted || coverSt == ArtworkStatus::Valid) metadata["cover"] = true;
                        if (iconCommitted || iconSt == ArtworkStatus::Valid) metadata["icon"] = true;
                        return true;
                    });
                }
            }
        } catch (const std::exception& ex) {
            cleanupAppStaging(app.titleId);
            noteServiceFailure(ex);
            DebugLog::log("[steamgriddb] '%s' failed: %s", app.title.c_str(), ex.what());
        }

        updateStatus([&](Status& s) {
            ++s.completed;
            if (hasDeferredCategory || (serviceStop && !matched)) ++s.deferred;
            else if (matched) ++s.matched;
            else ++s.failed;
            s.progress01 = s.total > 0
                ? static_cast<float>(s.completed) / static_cast<float>(s.total) : 1.f;
            s.lastCompletedTitleId = app.titleId;
        });
    }

    updateStatus([&](Status& s) {
        s.running = false;
        s.finished = true;
        s.progress01 = 1.f;
        std::string msg = "Scan complete (" + std::to_string(s.matched) + " updated, "
                        + std::to_string(s.failed) + " missing";
        if (serviceStop)
            msg = "Scan stopped: " + serviceStopReason + " (" + std::to_string(s.matched) + " updated";
        if (s.deferred > 0) {
            msg += ", " + std::to_string(s.deferred) + " deferred - rescan needed";
        }
        msg += ").";
        s.message = msg;
    });
    m_running.store(false);
}
