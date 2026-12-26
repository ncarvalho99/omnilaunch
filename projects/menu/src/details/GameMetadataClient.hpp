#pragma once

#include <cstdint>
#include <functional>
#include <future>
#include <mutex>
#include <string>
#include <vector>

#include <switchu/service_endpoints.hpp>

#include "details/MetadataFailure.hpp"

namespace nxui {
class ThreadPool;
}

// The console never talks to IGDB or Metacritic directly.  This small client
// consumes the normalised, cached SwitchU API contract so the credentials and
// source-specific parsers stay on the private service.
class GameMetadataClient {
public:
    enum class Phase { Idle, Loading, Ready, Failed };

    struct Snapshot {
        Phase phase = Phase::Idle;
        bool found = false;
        std::string title;
        std::string summary;
        std::string storyline;
        std::string releaseDate;
        std::vector<std::string> developers;
        std::vector<std::string> publishers;
        std::vector<std::string> genres;
        std::vector<std::string> themes;
        std::vector<std::string> gameModes;
        std::vector<std::string> screenshots;
        float hoursHastily = 0.f;
        float hoursMain = 0.f;
        float hoursCompletionist = 0.f;
        int metascore = -1;
        float userscore = -1.f;
        std::string error;
        // Typed cause of Phase::Failed, so the UI can tell an authentication
        // rejection from a temporary service failure or an offline console. A
        // failure is never an authoritative "no metadata" (found stays false).
        metadata::Failure failure = metadata::Failure::None;
        double retryAfterSeconds = 0.0;
        std::uint64_t revision = 0;
    };

    static constexpr const char* kServiceUrl = switchu::endpoints::kMetadataBaseUrl;
    static constexpr const char* kLegacyServiceUrl = switchu::endpoints::kLegacyApiBaseUrl;
    static constexpr int kOverallDeadlineMs = 12000;

    using HttpTransport = std::function<std::string(const std::string& url)>;

    void load(nxui::ThreadPool& pool, std::string title, std::string platform);
    // Invalidate in-flight results and clear the prior title's metadata.
    void clear();
    Snapshot snapshot() const;

    // Public fetch with injectable transport for deterministic routing verification and testing
    static Snapshot fetch(std::string title, std::string platform, std::uint64_t revision,
                          const HttpTransport& transport = nullptr);

private:
    mutable std::mutex m_mutex;
    Snapshot m_snapshot;
    std::future<void> m_future;
    std::uint64_t m_revision = 0;
};
