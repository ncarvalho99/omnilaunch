#include "steamgriddb/SteamGridDbManager.hpp"
#include "GameMetadataClient.hpp"

#include "themeshop/ThemeHttp.hpp"
#include "core/DebugLog.hpp"

#include <nlohmann/json.hpp>
#include <nxui/core/I18n.hpp>
#include <nxui/core/ThreadPool.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <stdexcept>

namespace {

std::string encodeUrlComponent(const std::string& text) {
    static constexpr char hex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(text.size() * 3);
    for (unsigned char ch : text) {
        if (std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == '~') {
            out.push_back((char)ch);
        } else {
            out += '%';
            out += hex[ch >> 4];
            out += hex[ch & 0x0F];
        }
    }
    return out;
}

bool isHttpsUrl(const std::string& value) {
    return value.rfind("https://", 0) == 0 && value.size() <= 2048;
}

std::string readString(const nlohmann::json& json, const char* key,
                       const std::string& fallback = std::string()) {
    const auto it = json.find(key);
    if (it == json.end() || !it->is_string()) return fallback;
    return it->get<std::string>();
}

std::vector<std::string> readStrings(const nlohmann::json& json, const char* key) {
    std::vector<std::string> result;
    const auto it = json.find(key);
    if (it == json.end() || !it->is_array()) return result;
    for (const auto& value : *it) {
        if (value.is_string()) result.push_back(value.get<std::string>());
    }
    return result;
}

float readNumber(const nlohmann::json& json, const char* key, float fallback = 0.f) {
    const auto it = json.find(key);
    if (it == json.end() || !it->is_number()) return fallback;
    const float value = it->get<float>();
    return std::isfinite(value) ? value : fallback;
}

bool isAuthRejection(const std::string& msg) {
    return (msg.find("401") != std::string::npos ||
            msg.find("403") != std::string::npos ||
            msg.find("Unauthorized") != std::string::npos ||
            msg.find("Forbidden") != std::string::npos);
}

bool isEligibleForFallback(const std::string& msg) {
    if (isAuthRejection(msg)) return false;
    if (msg.find("cancelled") != std::string::npos || msg.find("Cancelled") != std::string::npos) {
        return false;
    }
    return (msg.find("HTTP error 404") != std::string::npos ||
            msg.find("HTTP error 5") != std::string::npos ||
            msg.find("timed out") != std::string::npos ||
            msg.find("timeout") != std::string::npos ||
            msg.find("Timeout") != std::string::npos ||
            msg.find("resolve host") != std::string::npos ||
            msg.find("Could not resolve") != std::string::npos ||
            msg.find("connection refused") != std::string::npos ||
            msg.find("failed to connect") != std::string::npos ||
            msg.find("HTTP request failed") != std::string::npos ||
            msg.find("runtime is unavailable") != std::string::npos ||
            msg.find("unavailable") != std::string::npos);
}

} // namespace

void GameMetadataClient::load(nxui::ThreadPool& pool, std::string title, std::string platform) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::uint64_t revision = ++m_revision;
    m_snapshot = {};
    m_snapshot.phase = Phase::Loading;
    m_snapshot.revision = revision;
    m_future = pool.submit([this, title = std::move(title), platform = std::move(platform), revision]() {
        Snapshot next;
        try {
            next = fetch(title, platform, revision, nullptr);
        } catch (const themeshop::http::Cancelled&) {
            next.phase = Phase::Failed;
            next.error = "Cancelled";
            next.revision = revision;
        } catch (const std::exception& ex) {
            next.phase = Phase::Failed;
            next.error = ex.what();
            next.revision = revision;
        } catch (...) {
            next.phase = Phase::Failed;
            next.error = "Unknown metadata error";
            next.revision = revision;
        }
        std::lock_guard<std::mutex> resultLock(m_mutex);
        if (revision == m_revision)
            m_snapshot = std::move(next);
    });
}

void GameMetadataClient::clear() {
    std::lock_guard<std::mutex> lock(m_mutex);
    ++m_revision;
    m_snapshot = {};
    m_snapshot.revision = m_revision;
}

GameMetadataClient::Snapshot GameMetadataClient::snapshot() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_snapshot;
}

GameMetadataClient::Snapshot GameMetadataClient::fetch(std::string title, std::string platform,
                                                       std::uint64_t revision,
                                                       const HttpTransport& customTransport) {
    const auto executeGet = [&customTransport](const std::string& url) -> std::string {
        if (customTransport) {
            return customTransport(url);
        }
        return themeshop::http::getText(url);
    };

    auto makeQuery = [](const std::string& t, const std::string& p) -> std::string {
        return "?title=" + encodeUrlComponent(t)
            + "&platform=" + encodeUrlComponent(p)
            + "&language="
            + encodeUrlComponent(nxui::I18n::instance().activeLanguageTag());
    };

    std::string query = makeQuery(title, platform);

    const auto startTime = std::chrono::steady_clock::now();
    const auto deadline = startTime + std::chrono::milliseconds(kOverallDeadlineMs);

    auto checkDeadline = [&]() {
        if (std::chrono::steady_clock::now() >= deadline) {
            throw std::runtime_error("Metadata request deadline exceeded");
        }
    };

    bool usedLegacy = false;
    std::string metaRaw;

    // 1. Fetch metadata with explicit bounded fallback
    const std::string primaryMetaUrl = std::string(kServiceUrl) + "/v1/metadata" + query;
    try {
        metaRaw = executeGet(primaryMetaUrl);
    } catch (const themeshop::http::Cancelled&) {
        throw;
    } catch (const std::exception& ex) {
        const std::string msg = ex.what();
        if (msg.find("cancelled") != std::string::npos || msg.find("Cancelled") != std::string::npos) {
            throw;
        }
        if (isAuthRejection(msg)) {
            DebugLog::log("[metadata] Primary auth rejection (%s) - refusing fallback", msg.c_str());
            throw;
        }
        if (!isEligibleForFallback(msg)) {
            DebugLog::log("[metadata] Ineligible failure (%s) - refusing fallback", msg.c_str());
            throw;
        }
        checkDeadline();
        usedLegacy = true;
        const std::string legacyMetaUrl = std::string(kLegacyServiceUrl) + "/v1/metadata" + query;
        DebugLog::log("[metadata] Primary failed (%s) - falling back to legacy %s", msg.c_str(), legacyMetaUrl.c_str());
        // Call legacy ONCE; if this fails, it throws and is NOT retried
        metaRaw = executeGet(legacyMetaUrl);
    }

    nlohmann::json metadata = nlohmann::json::parse(metaRaw);

    // Bounded canonical identity fallback upon confirmed absence ("found": false)
    // Preserves distinguishing between sequels while expanding common search aliases (e.g. Forza Horizon 1 -> Forza Horizon)
    if (!metadata.value("found", false)) {
        const std::string alias = SteamGridDbManager::expandQueryAlias(title);
        if (!alias.empty() && alias != title) {
            const std::string aliasQuery = makeQuery(alias, platform);
            const std::string aliasUrl = std::string(usedLegacy ? kLegacyServiceUrl : kServiceUrl) + "/v1/metadata" + aliasQuery;
            try {
                checkDeadline();
                const std::string aliasRaw = executeGet(aliasUrl);
                const nlohmann::json aliasMeta = nlohmann::json::parse(aliasRaw);
                if (aliasMeta.value("found", false)) {
                    DebugLog::log("[metadata] Alias expansion matched '%s' -> '%s' on platform %s",
                                  title.c_str(), alias.c_str(), platform.c_str());
                    metadata = aliasMeta;
                    metaRaw = aliasRaw;
                    query = aliasQuery;
                }
            } catch (const themeshop::http::Cancelled&) {
                throw;
            } catch (const std::exception& ex) {
                if (isAuthRejection(ex.what())) throw;
                DebugLog::log("[metadata] Alias expansion request for '%s' failed: %s", alias.c_str(), ex.what());
            }
        }
    }

    // 2. Fetch scores with explicit bounded fallback using resolved query
    // If usedLegacy is true, query legacy scores directly ONCE (prevents duplicate legacy retries)
    // If usedLegacy is false, query primary scores first, falling back to legacy scores at most once
    std::string scoreRaw;
    bool scoresLoaded = false;
    const std::string scoreUrl = std::string(usedLegacy ? kLegacyServiceUrl : kServiceUrl) + "/v1/scores" + query;

    try {
        checkDeadline();
        scoreRaw = executeGet(scoreUrl);
        scoresLoaded = true;
    } catch (const themeshop::http::Cancelled&) {
        throw;
    } catch (const std::exception& ex) {
        const std::string msg = ex.what();
        if (msg.find("cancelled") != std::string::npos || msg.find("Cancelled") != std::string::npos) {
            throw;
        }
        if (isAuthRejection(msg)) {
            throw;
        }
        if (!usedLegacy && isEligibleForFallback(msg)) {
            try {
                checkDeadline();
                const std::string legacyScoreUrl = std::string(kLegacyServiceUrl) + "/v1/scores" + query;
                DebugLog::log("[metadata] Primary scores failed (%s) - falling back to legacy %s", msg.c_str(), legacyScoreUrl.c_str());
                scoreRaw = executeGet(legacyScoreUrl);
                scoresLoaded = true;
            } catch (const themeshop::http::Cancelled&) {
                throw;
            } catch (const std::exception& legEx) {
                if (isAuthRejection(legEx.what())) throw;
                DebugLog::log("[metadata] Legacy scores failed (%s) - scores unavailable", legEx.what());
            }
        } else {
            DebugLog::log("[metadata] Scores fetch failed (%s) - scores unavailable", msg.c_str());
        }
    }

    nlohmann::json scores = nlohmann::json::object();
    if (scoresLoaded && !scoreRaw.empty()) {
        try {
            scores = nlohmann::json::parse(scoreRaw);
        } catch (const std::exception& parseEx) {
            DebugLog::log("[metadata] Failed to parse scores JSON: %s", parseEx.what());
        }
    }

    Snapshot result;
    result.phase = Phase::Ready;
    result.revision = revision;
    result.found = metadata.value("found", false);
    result.title = readString(metadata, "title", title);
    result.summary = readString(metadata, "summary");
    result.storyline = readString(metadata, "storyline");
    result.releaseDate = readString(metadata, "releaseDate");
    result.developers = readStrings(metadata, "developers");
    result.publishers = readStrings(metadata, "publishers");
    result.genres = readStrings(metadata, "genres");
    result.themes = readStrings(metadata, "themes");
    result.gameModes = readStrings(metadata, "gameModes");
    for (const auto& url : readStrings(metadata, "screenshots")) {
        if (isHttpsUrl(url)) result.screenshots.push_back(url);
    }

    const auto times = metadata.find("timeToBeat");
    if (times != metadata.end() && times->is_object()) {
        result.hoursHastily = readNumber(*times, "hastily");
        result.hoursMain = readNumber(*times, "main");
        result.hoursCompletionist = readNumber(*times, "completionist");
    }
    const auto metascore = scores.find("metascore");
    if (metascore != scores.end() && metascore->is_object()) {
        const float value = readNumber(*metascore, "value", -1.f);
        if (value >= 0.f && value <= 100.f) result.metascore = (int)std::lround(value);
    }
    const auto userscore = scores.find("userScore");
    if (userscore != scores.end() && userscore->is_object()) {
        const float value = readNumber(*userscore, "value", -1.f);
        if (value >= 0.f && value <= 10.f) result.userscore = value;
    }
    return result;
}
