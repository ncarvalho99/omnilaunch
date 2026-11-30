#include "YouTubeClient.hpp"

#include "ThemeHttp.hpp"
#include "core/BackgroundThread.hpp"
#include "core/DebugLog.hpp"

#include <nxui/core/GpuDevice.hpp>
#include <nxui/core/Renderer.hpp>
#include <nxui/core/ThreadPool.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <thread>

#include <sys/stat.h>

namespace {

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

std::string normalizedComparison(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (std::isalnum(c))
            out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

std::string formatBytes(std::uint64_t bytes) {
    if (bytes == 0)
        return "0 B";
    constexpr std::uint64_t kKiB = 1024;
    constexpr std::uint64_t kMiB = 1024 * 1024;
    constexpr std::uint64_t kGiB = 1024 * 1024 * 1024;
    char buffer[32];
    if (bytes >= kGiB) {
        std::snprintf(buffer, sizeof(buffer), "%.1f GB", static_cast<double>(bytes) / kGiB);
    } else if (bytes >= kMiB) {
        std::snprintf(buffer, sizeof(buffer), "%.1f MB", static_cast<double>(bytes) / kMiB);
    } else if (bytes >= kKiB) {
        std::snprintf(buffer, sizeof(buffer), "%.0f KB", static_cast<double>(bytes) / kKiB);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%llu B", static_cast<unsigned long long>(bytes));
    }
    return buffer;
}

} // namespace

YouTubeClient::YouTubeClient() {
    loadInstalledTracks();
}

YouTubeClient::~YouTubeClient() {
    cancelSearch();
    std::unique_lock<std::mutex> lk(m_tasksMutex);
    m_tasksIdle.wait(lk, [this] { return m_tasksInFlight == 0; });
}

void YouTubeClient::submit(std::function<void()> task) {
    {
        std::lock_guard<std::mutex> lk(m_tasksMutex);
        ++m_tasksInFlight;
    }
    auto wrapped = [this, task = std::move(task)]() {
        task();
        // Last statement: after the notify the destructor may return.
        std::lock_guard<std::mutex> lk(m_tasksMutex);
        if (--m_tasksInFlight == 0)
            m_tasksIdle.notify_all();
    };
    if (m_pool)
        m_pool->submit(std::move(wrapped));
    else
        runInBackground(std::move(wrapped));
}

std::string YouTubeClient::musicDirectory() {
    return "sdmc:/config/OmniLaunch/music";
}

std::string YouTubeClient::sanitizeFilename(const std::string& name) {
    std::string clean;
    clean.reserve(name.size());
    for (std::size_t i = 0; i < name.size(); ++i) {
        const char c = name[i];
        unsigned char uc = static_cast<unsigned char>(c);
        if (uc >= 0x80) {
            // Keep accented, CJK and other non-ASCII letters (FAT32/exFAT store
            // UTF-8 names; "MÖBIUS" used to be saved as "MBIUS"). Copy one
            // whole, well-formed sequence; drop stray bytes and emoji/symbol
            // planes, which the SD file browser and the player font may not draw.
            int len = (uc & 0xE0) == 0xC0 ? 2 : (uc & 0xF0) == 0xE0 ? 3 : (uc & 0xF8) == 0xF0 ? 4 : 0;
            bool wellFormed = len > 0 && i + len <= name.size();
            for (int k = 1; wellFormed && k < len; ++k)
                wellFormed = (static_cast<unsigned char>(name[i + k]) & 0xC0) == 0x80;
            if (!wellFormed)
                continue; // drop this one stray byte only
            bool ok = true;
            if (len == 4)
                ok = false; // U+10000 and above: emoji and styled math letters
            if (ok && len == 3) {
                const unsigned cp = ((uc & 0x0Fu) << 12) |
                                    ((static_cast<unsigned char>(name[i + 1]) & 0x3Fu) << 6) |
                                    (static_cast<unsigned char>(name[i + 2]) & 0x3Fu);
                // Invisible marks, symbols/dingbats and private use.
                if ((cp >= 0x2000 && cp <= 0x206F) || (cp >= 0x2190 && cp <= 0x2BFF) ||
                    (cp >= 0xE000 && cp <= 0xF8FF) || (cp >= 0xFE00 && cp <= 0xFE0F) || cp == 0xFEFF ||
                    cp >= 0xFFF0)
                    ok = false;
            }
            if (ok)
                clean.append(name, i, static_cast<std::size_t>(len));
            i += static_cast<std::size_t>(len) - 1;
            continue;
        }
        if ((uc >= 'a' && uc <= 'z') ||
            (uc >= 'A' && uc <= 'Z') ||
            (uc >= '0' && uc <= '9') ||
            uc == ' ' || uc == '-' || uc == '_' || uc == '.' ||
            uc == '(' || uc == ')' || uc == '[' || uc == ']' ||
            uc == '\'' || uc == ',') {
            clean.push_back(c);
        } else if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' ||
                   c == '"' || c == '<' || c == '>' || c == '|' || c == '\n' || c == '\r' || c == '\t') {
            clean.push_back('_');
        }
    }
    // Collapse multiple consecutive spaces and underscores
    std::string result;
    result.reserve(clean.size());
    for (char c : clean) {
        if (c == ' ' && !result.empty() && result.back() == ' ')
            continue;
        if (c == '_' && !result.empty() && result.back() == '_')
            continue;
        result.push_back(c);
    }
    while (!result.empty() && (result.back() == ' ' || result.back() == '.' || result.back() == '_'))
        result.pop_back();
    while (!result.empty() && (result.front() == ' ' || result.front() == '.' || result.front() == '_'))
        result.erase(result.begin());
    if (result.empty())
        result = "track";
    if (result.size() > 80) {
        // Cut on a character boundary, never inside a UTF-8 sequence.
        std::size_t cut = 80;
        while (cut > 0 && (static_cast<unsigned char>(result[cut]) & 0xC0) == 0x80)
            --cut;
        result.resize(cut);
        while (!result.empty() && (result.back() == ' ' || result.back() == '.'))
            result.pop_back();
        if (result.empty())
            result = "track";
    }
    return result;
}

void YouTubeClient::setCollection(Collection c) {
    std::lock_guard<std::mutex> lk(m_tracksMutex);
    m_collection = c;
}

YouTubeClient::Collection YouTubeClient::collection() const {
    std::lock_guard<std::mutex> lk(m_tracksMutex);
    return m_collection;
}

const std::vector<YouTubeClient::TrackItem>& YouTubeClient::viewLocked(Collection c) const {
    switch (c) {
    case Collection::Results: return m_results;
    case Collection::Recent: return m_recent;
    case Collection::Library:
    default: return m_library;
    }
}

size_t YouTubeClient::collectionCount(Collection c) const {
    std::lock_guard<std::mutex> lk(m_tracksMutex);
    return viewLocked(c).size();
}

bool YouTubeClient::recentAvailable() const {
    std::lock_guard<std::mutex> lk(m_tracksMutex);
    return m_recentReliable;
}

std::uint64_t YouTubeClient::libraryBytes() const {
    std::lock_guard<std::mutex> lk(m_tracksMutex);
    return m_libraryBytes;
}

size_t YouTubeClient::trackCount() const {
    std::lock_guard<std::mutex> lk(m_tracksMutex);
    return viewLocked(m_collection).size();
}

bool YouTubeClient::getTrack(size_t index, TrackItem& outTrack) const {
    std::lock_guard<std::mutex> lk(m_tracksMutex);
    const auto& view = viewLocked(m_collection);
    if (index < view.size()) {
        outTrack = view[index];
        return true;
    }
    return false;
}

int YouTubeClient::indexOfId(const std::string& id) const {
    std::lock_guard<std::mutex> lk(m_tracksMutex);
    return music::indexOfId(viewLocked(m_collection), id);
}

bool YouTubeClient::getTrackById(const std::string& id, TrackItem& outTrack) const {
    std::lock_guard<std::mutex> lk(m_tracksMutex);
    const Collection order[] = {m_collection, Collection::Library, Collection::Results, Collection::Recent};
    for (Collection c : order) {
        const auto& view = viewLocked(c);
        const int i = music::indexOfId(view, id);
        if (i >= 0) {
            outTrack = view[static_cast<size_t>(i)];
            return true;
        }
    }
    return false;
}

bool YouTubeClient::getTrackInView(const std::string& id, TrackItem& outTrack) const {
    std::lock_guard<std::mutex> lk(m_tracksMutex);
    const auto& view = viewLocked(m_collection);
    const int i = music::indexOfId(view, id);
    if (i < 0)
        return false;
    outTrack = view[static_cast<size_t>(i)];
    return true;
}

YouTubeClient::TrackItem* YouTubeClient::findResultLocked(const std::string& id) {
    const int i = music::indexOfId(m_results, id);
    return i >= 0 ? &m_results[static_cast<size_t>(i)] : nullptr;
}

std::string YouTubeClient::lastSearchError() const {
    std::lock_guard<std::mutex> lk(m_tracksMutex);
    return m_lastSearchError;
}

void YouTubeClient::cancelSearch() {
    m_cancelRequested.store(true, std::memory_order_release);
}

void YouTubeClient::clearResults() {
    std::lock_guard<std::mutex> lk(m_tracksMutex);
    m_results.clear();
    m_lastSearchError.clear();
}

void YouTubeClient::search(const std::string& query, SearchCallback cb) {
    if (query.empty()) {
        clearResults();
        if (cb) cb(true, "");
        return;
    }

    {
        std::lock_guard<std::mutex> lk(m_tracksMutex);
        if (m_isSearching.load(std::memory_order_acquire)) {
            // One search at a time: the newer request replaces the running one,
            // which is told to stop, and starts the moment it has. It used to be
            // dropped, leaving an empty grid after the Theme Shop was reopened.
            m_pendingQuery = query;
            m_cancelRequested.store(true, std::memory_order_release);
            if (cb) cb(true, "");
            return;
        }
        m_isSearching.store(true, std::memory_order_release);
        m_cancelRequested.store(false, std::memory_order_release);
        m_pendingQuery.clear();
    }

    auto task = [this, query, cb]() {
        DebugLog::log("[youtube] Starting search");
        std::vector<TrackItem> items;
        std::string err;

        // 1. Try backend service first (only if configured)
        if (!m_backendUrl.empty()) {
            try {
                items = searchBackend(query);
                DebugLog::log("[youtube] Backend returned %zu results", items.size());
            } catch (const std::exception& ex) {
                DebugLog::log("[youtube] Backend search failed: %s, falling back to InnerTube", ex.what());
            } catch (...) {
                DebugLog::log("[youtube] Backend search failed with unknown exception");
            }
        }

        // 2. Fall back to direct YouTube InnerTube search if backend returned nothing
        if (items.empty() && !m_cancelRequested.load(std::memory_order_acquire)) {
            try {
                items = searchInnerTube(query);
                DebugLog::log("[youtube] InnerTube returned %zu results", items.size());
            } catch (const std::exception& ex) {
                err = ex.what();
                DebugLog::log("[youtube] InnerTube search failed: %s", ex.what());
            } catch (...) {
                err = "Unknown search error";
            }
        }

        // Commit, finish and pick up a waiting request in one critical section,
        // so neither a late result nor a new request can slip past the other. A
        // failed search keeps the previous results; one that found nothing
        // replaces them with an empty list; the Library is never touched.
        std::string next;
        bool cancelled = false;
        {
            std::lock_guard<std::mutex> lk(m_tracksMutex);
            cancelled = m_cancelRequested.load(std::memory_order_acquire);
            if (!cancelled) {
                m_lastSearchError = err;
                if (err.empty()) {
                    music::dedupeById(items);
                    m_results = std::move(items);
                    syncResultsLocked();
                }
            }
            next = std::move(m_pendingQuery);
            m_pendingQuery.clear();
            m_isSearching.store(false, std::memory_order_release);
        }

        if (cb) {
            if (cancelled)
                cb(next.empty() ? false : true, next.empty() ? "Search cancelled" : "");
            else
                cb(err.empty(), err);
        }
        if (!next.empty())
            search(next); // from this worker: submit() counts it before this task ends
    };

    submit(std::move(task));
}
std::vector<YouTubeClient::TrackItem> YouTubeClient::searchBackend(const std::string& query) {
    std::string url = m_backendUrl + "/api/search?q=" + percentEncode(query) + "&limit=24";
    std::string resp = themeshop::http::getText(url);
    if (resp.empty())
        return {};

    auto root = nlohmann::json::parse(resp);
    if (!root.contains("items") || !root["items"].is_array())
        return {};

    std::vector<TrackItem> items;
    for (const auto& it : root["items"]) {
        TrackItem track;
        track.id = it.value("id", "");
        track.title = it.value("title", "");
        track.author = it.value("author", "");
        track.duration = it.value("duration", "0:00");
        track.thumbnailUrl = it.value("thumbnail", "");
        if (!track.id.empty() && !track.title.empty()) {
            items.push_back(std::move(track));
        }
    }
    return items;
}

std::vector<YouTubeClient::TrackItem> YouTubeClient::searchInnerTube(const std::string& query) {
    std::string url = "https://www.youtube.com/youtubei/v1/search";
    nlohmann::json payload;
    payload["context"]["client"]["clientName"] = "WEB";
    payload["context"]["client"]["clientVersion"] = "2.20240101.00.00";
    payload["context"]["client"]["hl"] = "en";
    payload["context"]["client"]["gl"] = "US";
    payload["query"] = query;

    std::string resp = themeshop::http::postJson(url, payload.dump());
    if (resp.empty())
        return {};

    auto root = nlohmann::json::parse(resp);
    std::vector<TrackItem> items;

    try {
        const auto& contents = root["contents"]["twoColumnSearchResultsRenderer"]["primaryContents"]["sectionListRenderer"]["contents"];
        for (const auto& section : contents) {
            if (!section.contains("itemSectionRenderer") || !section["itemSectionRenderer"].contains("contents"))
                continue;
            const auto& itemSection = section["itemSectionRenderer"]["contents"];
            for (const auto& item : itemSection) {
                if (!item.contains("videoRenderer"))
                    continue;
                const auto& vr = item["videoRenderer"];
                TrackItem track;
                track.id = vr.value("videoId", "");
                if (track.id.empty())
                    continue;

                if (vr.contains("title")) {
                    if (vr["title"].contains("runs") && vr["title"]["runs"].is_array() && !vr["title"]["runs"].empty()) {
                        track.title = vr["title"]["runs"][0].value("text", "");
                    } else {
                        track.title = vr["title"].value("simpleText", "");
                    }
                }

                if (vr.contains("ownerText") && vr["ownerText"].contains("runs") && !vr["ownerText"]["runs"].empty()) {
                    track.author = vr["ownerText"]["runs"][0].value("text", "");
                } else if (vr.contains("shortBylineText") && vr["shortBylineText"].contains("runs") && !vr["shortBylineText"]["runs"].empty()) {
                    track.author = vr["shortBylineText"]["runs"][0].value("text", "");
                }

                if (vr.contains("lengthText")) {
                    track.duration = vr["lengthText"].value("simpleText", "0:00");
                } else {
                    track.duration = "0:00";
                }

                if (vr.contains("thumbnail") && vr["thumbnail"].contains("thumbnails") && vr["thumbnail"]["thumbnails"].is_array() && !vr["thumbnail"]["thumbnails"].empty()) {
                    track.thumbnailUrl = vr["thumbnail"]["thumbnails"].back().value("url", "");
                }
                if (track.thumbnailUrl.empty()) {
                    track.thumbnailUrl = "https://i.ytimg.com/vi/" + track.id + "/hqdefault.jpg";
                }

                if (!track.id.empty() && !track.title.empty()) {
                    items.push_back(std::move(track));
                    if (items.size() >= 24)
                        break;
                }
            }
            if (items.size() >= 24)
                break;
        }
    } catch (const std::exception& ex) {
        DebugLog::log("[youtube] InnerTube parse warning: %s", ex.what());
    }

    return items;
}

std::string YouTubeClient::resolveStreamUrl(const std::string& videoId, const std::string& /*title*/, StatusProgressCallback onProgress) {
    // The project backend fetches the audio and serves it already converted to
    // MP3 from /api/download. Media URLs resolved by the backend are bound to the
    // network that resolved them, so the console never fetches YouTube media
    // directly. Public converters and Invidious mirrors were removed: they
    // refuse these requests (HTTP 401/403/530).
    const std::string backend = m_backendUrl.empty() ? std::string(kDefaultBackendUrl) : m_backendUrl;
    if (onProgress) onProgress("Conectando ao servidor...", 0.05f);
    try {
        const std::string health = themeshop::http::getText(backend + "/api/health");
        if (health.empty())
            throw std::runtime_error("empty health response");
    } catch (const std::exception& ex) {
        DebugLog::log("[youtube] Backend %s unavailable: %s", backend.c_str(), ex.what());
        throw std::runtime_error("Music server unavailable");
    }
    // Ask the backend to prepare the MP3 and poll until it is cached there. The
    // conversion takes 30-90 s; holding one HTTP request open that long tripped
    // the transfer timeout and crawled at encoder speed. Each poll is short.
    DebugLog::log("[youtube] Preparing %s on backend %s", videoId.c_str(), backend.c_str());
    const std::string prepareUrl = backend + "/api/prepare?id=" + videoId;
    const auto started = std::chrono::steady_clock::now();
    constexpr int kPrepareLimitSeconds = 300;
    int failures = 0;
    for (;;) {
        const int elapsed = static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - started).count());
        if (elapsed > kPrepareLimitSeconds)
            throw std::runtime_error("Music server took too long to convert this track");

        std::string status;
        std::uint64_t preparedBytes = 0;
        try {
            const auto root = nlohmann::json::parse(themeshop::http::getText(prepareUrl));
            status = root.value("status", "");
            preparedBytes = root.value("bytes", static_cast<std::uint64_t>(0));
            failures = 0;
        } catch (const std::exception& ex) {
            // HTTP 502 = every route failed on the server; other errors are
            // transient (network blips) and are retried a few times.
            const std::string what = ex.what();
            DebugLog::log("[youtube] prepare poll failed for %s: %s", videoId.c_str(), what.c_str());
            if (what.find("HTTP error 502") != std::string::npos)
                throw std::runtime_error("Music server could not fetch this track");
            if (++failures >= 4)
                throw;
        }

        if (status == "ready") {
            DebugLog::log("[youtube] %s ready on backend after %d s (%llu bytes)", videoId.c_str(), elapsed,
                          static_cast<unsigned long long>(preparedBytes));
            if (onProgress) onProgress("Download pronto! Iniciando transferência...", 0.25f);
            return backend + "/api/download?id=" + videoId;
        }

        if (onProgress) {
            std::string msg = "Convertendo áudio no servidor... (" + std::to_string(elapsed) + "s";
            if (preparedBytes > 0)
                msg += ", " + formatBytes(preparedBytes);
            msg += ")";
            const float ratio = std::min(static_cast<float>(elapsed) / 90.0f, 1.0f);
            onProgress(msg, 0.10f + 0.14f * ratio);
        }
        std::this_thread::sleep_for(std::chrono::seconds(2));
    }
}

namespace {

constexpr std::int64_t kMinValidTime = 946684800; // 2000-01-01: below this the card clock was never set

std::int64_t fileModifiedAt(const std::string& path) {
    struct stat st {};
    if (::stat(path.c_str(), &st) != 0)
        return 0;
    return st.st_mtime >= kMinValidTime ? static_cast<std::int64_t>(st.st_mtime) : 0;
}

// <stem>.json next to the audio: remembers which video a file came from, so a
// later search matches it by id instead of by a name guess. Not a song file
// extension, so no player scan ever lists it.
std::string sidecarPathFor(const std::string& audioPath) {
    return std::filesystem::path(audioPath).replace_extension(".json").string();
}

void readSidecar(const std::string& audioPath, music::TrackItem& track) {
    std::ifstream in(sidecarPathFor(audioPath), std::ios::binary);
    if (!in)
        return;
    try {
        const auto root = nlohmann::json::parse(in, nullptr, true, true);
        if (!root.is_object())
            return;
        const std::string id = root.value("id", std::string());
        if (music::validVideoId(id))
            track.sourceId = id;
        const std::string title = root.value("title", std::string());
        if (!title.empty())
            track.title = title;
        track.author = root.value("author", std::string());
        const std::string duration = root.value("duration", std::string());
        if (music::durationSeconds(duration) > 0)
            track.duration = duration;
    } catch (...) {
        // A damaged sidecar only loses the extra metadata.
    }
}

bool writeSidecar(const std::string& audioPath, const music::TrackItem& track) {
    const std::string path = sidecarPathFor(audioPath);
    const std::string tmp = path + ".tmp";
    nlohmann::json root;
    root["id"] = track.id;
    root["title"] = track.title;
    root["author"] = track.author;
    root["duration"] = track.duration;
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            DebugLog::log("[youtube] Failed to open sidecar tmp for writing: %s", tmp.c_str());
            return false;
        }
        out << root.dump();
        if (!out) {
            DebugLog::log("[youtube] Failed to write sidecar content to: %s", tmp.c_str());
            out.close();
            std::error_code ec;
            std::filesystem::remove(tmp, ec);
            return false;
        }
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
    ec.clear();
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        DebugLog::log("[youtube] Failed to rename sidecar %s to %s (ec=%d)", tmp.c_str(), path.c_str(), ec.value());
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return std::filesystem::is_regular_file(path, ec);
}

} // namespace

void YouTubeClient::loadInstalledTracks() {
    std::uint64_t scan = 0;
    {
        std::lock_guard<std::mutex> lk(m_tracksMutex);
        scan = ++m_scanStarted;
    }
    std::string musicDir = musicDirectory();
    std::vector<TrackItem> items;
    std::uint64_t totalBytes = 0;
    std::error_code ec;
    if (std::filesystem::is_directory(musicDir, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(musicDir, ec)) {
            if (ec) {
                ec.clear();
                continue;
            }
            if (!entry.is_regular_file(ec))
                continue;

            const std::string filename = entry.path().filename().string();
            if (filename.empty() || filename.front() == '.')
                continue;

            std::error_code szEc;
            auto sz = entry.file_size(szEc);
            if (!szEc && sz < 1024)
                continue;

            std::string ext = entry.path().extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

            if (ext == ".mp3" || ext == ".ogg" || ext == ".wav") {
                TrackItem track;
                track.id = "local:" + filename;
                track.title = entry.path().stem().string();
                track.isDownloaded = true;
                track.localFilePath = entry.path().string();
                track.statusText = "✓ Instalado";
                track.sizeBytes = szEc ? 0 : static_cast<std::uint64_t>(sz);
                track.modifiedAt = fileModifiedAt(track.localFilePath);
                readSidecar(track.localFilePath, track);
                // A file downloaded here keeps its video id, so its cover is the
                // one the search results already cached.
                if (!track.sourceId.empty())
                    track.id = track.sourceId;

                std::string thumbPath = entry.path().string().substr(0, entry.path().string().find_last_of('.')) + ".jpg";
                std::error_code thumbEc;
                if (std::filesystem::exists(thumbPath, thumbEc)) {
                    track.thumbnailUrl = "file://" + thumbPath;
                }

                totalBytes += track.sizeBytes;
                items.push_back(std::move(track));
            }
        }
    }

    // Two files can claim one id; the id has to stay unique inside a list.
    // Files whose stem exactly matches track.id take precedence.
    {
        std::sort(items.begin(), items.end(), [](const TrackItem& a, const TrackItem& b) {
            const std::string stemA = std::filesystem::path(a.localFilePath).stem().string();
            const std::string stemB = std::filesystem::path(b.localFilePath).stem().string();
            const bool exactA = (!a.id.empty() && stemA == a.id);
            const bool exactB = (!b.id.empty() && stemB == b.id);
            if (exactA != exactB)
                return exactA;
            return a.title < b.title;
        });

        std::vector<TrackItem> unique;
        unique.reserve(items.size());
        for (auto& it : items) {
            if (music::indexOfId(unique, it.id) >= 0)
                it.id = "local:" + std::filesystem::path(it.localFilePath).filename().string();
            unique.push_back(std::move(it));
        }
        std::sort(unique.begin(), unique.end(), [](const TrackItem& a, const TrackItem& b) {
            return a.title < b.title;
        });
        items = std::move(unique);
    }

    // "Recent" needs at least two different real timestamps to say anything.
    bool reliable = false;
    {
        std::int64_t first = 0;
        for (const auto& it : items) {
            if (it.modifiedAt <= 0)
                continue;
            if (first == 0)
                first = it.modifiedAt;
            else if (it.modifiedAt != first) {
                reliable = true;
                break;
            }
        }
    }

    std::lock_guard<std::mutex> lk(m_tracksMutex);
    // A scan that started earlier but finished later describes an older card.
    if (scan < m_scanCommitted)
        return;
    m_scanCommitted = scan;
    m_recent = music::recentOrder(items);
    m_library = std::move(items);
    m_libraryBytes = totalBytes;
    m_recentReliable = reliable;
    syncResultsLocked();
}

void YouTubeClient::reloadLibraryAsync() {
    submit([this]() { loadInstalledTracks(); });
}

bool YouTubeClient::deleteTrack(const std::string& trackId) {
    std::string pathToDelete;
    {
        std::lock_guard<std::mutex> lk(m_tracksMutex);
        const int lib = music::indexOfId(m_library, trackId);
        if (lib >= 0) {
            pathToDelete = m_library[static_cast<size_t>(lib)].localFilePath;
        } else {
            const int res = music::indexOfId(m_results, trackId);
            if (res >= 0)
                pathToDelete = m_results[static_cast<size_t>(res)].localFilePath;
        }
    }
    // Only a plain file directly inside the music folder is ours to remove.
    if (pathToDelete.empty() || !music::isInsideMusicDir(pathToDelete, musicDirectory())) {
        DebugLog::log("[youtube] Refused to delete '%s'", pathToDelete.c_str());
        return false;
    }

    std::error_code ec;
    const bool removed = std::filesystem::remove(pathToDelete, ec);
    const std::string thumbPath = pathToDelete.substr(0, pathToDelete.find_last_of('.')) + ".jpg";
    std::filesystem::remove(thumbPath, ec);
    std::filesystem::remove(sidecarPathFor(pathToDelete), ec);
    DebugLog::log("[youtube] Deleted track file: %s (removed=%d)", pathToDelete.c_str(), removed ? 1 : 0);

    // Drop it from the lists now; the rescan only confirms it.
    {
        std::lock_guard<std::mutex> lk(m_tracksMutex);
        auto gone = [&](const TrackItem& it) { return it.localFilePath == pathToDelete; };
        m_library.erase(std::remove_if(m_library.begin(), m_library.end(), gone), m_library.end());
        m_recent.erase(std::remove_if(m_recent.begin(), m_recent.end(), gone), m_recent.end());
        m_libraryBytes = 0;
        for (const auto& it : m_library)
            m_libraryBytes += it.sizeBytes;
        syncResultsLocked();
    }
    reloadLibraryAsync();
    return removed;
}

void YouTubeClient::refreshDownloadedStatus() {
    loadInstalledTracks();
}

void YouTubeClient::syncResultsLocked() {
    for (auto& track : m_results) {
        // A track counts as downloaded only when its own file is there:
        // 1. First priority: exact canonical video ID filename (<video_id>.mp3)
        // 2. Second priority: valid legacy download matching clean title and source ID
        //    (corrupted-name files like "Isaﾃｭas..." do not block downloading the new canonical file).
        // 3. Third priority: un-tagged legacy files matching normalized clean title.
        const std::string cleanName = sanitizeFilename(track.title);
        const std::string cleanNorm = normalizedComparison(cleanName);
        const TrackItem* match = nullptr;

        for (const auto& lib : m_library) {
            const std::string stem = std::filesystem::path(lib.localFilePath).stem().string();
            if (stem == track.id && lib.sourceId == track.id) {
                match = &lib;
                break;
            }
        }
        if (!match) {
            for (const auto& lib : m_library) {
                if (!lib.sourceId.empty() && lib.sourceId == track.id) {
                    const std::string stem = std::filesystem::path(lib.localFilePath).stem().string();
                    if (stem == cleanName || lib.title == track.title) {
                        match = &lib;
                        break;
                    }
                }
            }
        }
        if (!match && !cleanName.empty()) {
            for (const auto& lib : m_library) {
                // A file with a recorded video id belongs to that video only.
                if (!lib.sourceId.empty())
                    continue;
                const bool same = cleanNorm.empty() ? lib.title == cleanName
                                                    : normalizedComparison(lib.title) == cleanNorm;
                if (same) {
                    match = &lib;
                    break;
                }
            }
        }
        if (match) {
            track.isDownloaded = true;
            track.localFilePath = match->localFilePath;
            track.sizeBytes = match->sizeBytes;
            track.modifiedAt = match->modifiedAt;
            track.statusText = "✓ Instalado";
        } else {
            track.isDownloaded = false;
            track.localFilePath.clear();
            track.sizeBytes = 0;
            track.modifiedAt = 0;
            track.statusText.clear();
        }
        // The row may be a new object after a search; the running download is
        // found again by id.
        if (!m_activeDownloadId.empty() && track.id == m_activeDownloadId) {
            track.isDownloading = true;
            track.downloadProgress = m_activeDownloadProgress;
        } else {
            track.isDownloading = false;
            if (!track.isDownloaded)
                track.downloadProgress = 0.f;
        }
    }
}

bool YouTubeClient::downloadTrack(const std::string& trackId, StatusProgressCallback onProgress, CompleteCallback onComplete) {
    TrackItem track;
    {
        std::string refusal;
        {
            std::lock_guard<std::mutex> lk(m_tracksMutex);
            if (!music::isYouTubeVideoId(trackId)) {
                refusal = "Invalid YouTube video ID";
            } else {
                TrackItem* row = findResultLocked(trackId);
                if (!row) {
                    refusal = "Track not found";
                } else if (row->isDownloaded) {
                    refusal = "Already downloaded";
                } else if (m_isDownloading.exchange(true)) {
                    refusal = "Another download is already in progress";
                } else {
                    m_activeDownloadId = trackId;
                    m_activeDownloadProgress = 0.01f;
                    row->isDownloading = true;
                    row->downloadProgress = 0.01f;
                    track = *row;
                }
            }
        }
        if (!refusal.empty()) {
            if (onComplete) onComplete(false, "", refusal);
            return false;
        }
    }

    auto task = [this, track, onProgress, onComplete]() {
        std::string musicDir = musicDirectory();
        std::error_code ec;
        std::filesystem::create_directories(musicDir, ec);

        // Strict 11-char ASCII Video ID is used as stem.
        // Destination collision check: FAT32 is case-insensitive, while video IDs are case-sensitive.
        // Also protects against unrelated manually imported files.
        std::string baseStem = track.id;
        std::string chosenStem = baseStem;
        int collisionSuffix = 1;
        bool isReDownload = false;

        while (collisionSuffix <= 100) {
            std::string testAudio = musicDir + "/" + chosenStem + ".mp3";
            std::string testJson = musicDir + "/" + chosenStem + ".json";
            std::error_code checkEc;
            const bool audioExists = std::filesystem::exists(testAudio, checkEc);
            const bool jsonExists = std::filesystem::exists(testJson, checkEc);
            if (!audioExists && !jsonExists) {
                break; // Unoccupied slot found
            }

            // Slot occupied: check ownership in sidecar JSON
            std::string occOwner;
            if (jsonExists) {
                std::ifstream occIn(testJson, std::ios::binary);
                if (occIn) {
                    try {
                        auto j = nlohmann::json::parse(occIn, nullptr, false);
                        if (j.is_object()) occOwner = j.value("id", "");
                    } catch (...) {}
                }
            }

            if (occOwner == track.id) {
                // Same video ID: re-download / update of existing track
                isReDownload = true;
                break;
            }

            // Collision with an unrelated file or case-insensitive duplicate:
            // generate next deterministic stem: <video_id>_<suffix>
            chosenStem = baseStem + "_" + std::to_string(collisionSuffix++);
        }

        std::string destPath = musicDir + "/" + chosenStem + ".mp3";
        std::string thumbDestPath = musicDir + "/" + chosenStem + ".jpg";
        std::string sidecarDestPath = musicDir + "/" + chosenStem + ".json";
        std::string tempPath = musicDir + "/." + track.id + "_download.tmp";

        // Remove any previous temporary artifact
        std::filesystem::remove(tempPath, ec);
        ec.clear();

        DebugLog::log("[youtube] Starting download for '%s' (id=%s) to '%s'", track.title.c_str(), track.id.c_str(), destPath.c_str());

        bool success = false;
        std::string errorMsg;
        std::string registeredPath;

        try {
            std::string streamUrl = resolveStreamUrl(track.id, track.title, onProgress);
            DebugLog::log("[youtube] Resolved stream URL: %s", streamUrl.c_str());

            std::uint64_t expectedBytes = 5ULL * 1024ULL * 1024ULL;
            if (const std::uint64_t estimate = music::estimatedDownloadBytes(track.duration))
                expectedBytes = estimate;

            const std::string trackId = track.id;
            auto progressCb = [this, trackId, onProgress, expectedBytes](std::uint64_t dl, std::uint64_t total) {
                float p = 0.25f;
                std::string statusMsg;
                if (total > 0) {
                    float ratio = static_cast<float>(dl) / static_cast<float>(total);
                    p = 0.25f + 0.74f * std::clamp(ratio, 0.0f, 1.0f);
                    statusMsg = "Baixando: " + formatBytes(dl) + " / " + formatBytes(total);
                } else {
                    float ratio = std::clamp(static_cast<float>(dl) / static_cast<float>(expectedBytes), 0.0f, 0.98f);
                    p = 0.25f + 0.74f * ratio;
                    statusMsg = "Baixando: " + formatBytes(dl) + " / ~" + formatBytes(expectedBytes);
                }
                {
                    std::lock_guard<std::mutex> lk(m_tracksMutex);
                    m_activeDownloadProgress = p;
                    if (auto* current = findResultLocked(trackId))
                        current->downloadProgress = p;
                }
                if (onProgress) {
                    onProgress(statusMsg, p);
                }
            };

            std::uint64_t written = themeshop::http::getToFile(streamUrl, tempPath, progressCb);
            DebugLog::log("[youtube] Download finished: %llu bytes written to %s",
                          static_cast<unsigned long long>(written), tempPath.c_str());
            if (written <= 1024) {
                std::filesystem::remove(tempPath, ec);
                errorMsg = "Arquivo baixado corrompido ou incompleto (tamanho < 1KB)";
                DebugLog::log("[youtube] Downloaded file too small (%llu bytes)", static_cast<unsigned long long>(written));
            } else if (!music::isValidMp3File(tempPath)) {
                std::filesystem::remove(tempPath, ec);
                errorMsg = "Arquivo baixado não é um formato MP3 válido";
                DebugLog::log("[youtube] Downloaded file failed MP3 format validation: %s", tempPath.c_str());
            } else {
                bool placed = false;
                std::string bakAudio = destPath + ".bak";
                std::string bakJson = sidecarDestPath + ".bak";
                std::string bakThumb = thumbDestPath + ".bak";
                bool hasAudioBak = false;
                bool hasJsonBak = false;
                bool hasThumbBak = false;

                if (isReDownload) {
                    // Safe replacement: backup existing valid track files before placing new ones
                    std::error_code bakEc;
                    if (std::filesystem::exists(destPath, bakEc)) {
                        std::filesystem::remove(bakAudio, bakEc);
                        std::filesystem::rename(destPath, bakAudio, bakEc);
                        hasAudioBak = !bakEc;
                    }
                    if (std::filesystem::exists(sidecarDestPath, bakEc)) {
                        std::filesystem::remove(bakJson, bakEc);
                        std::filesystem::rename(sidecarDestPath, bakJson, bakEc);
                        hasJsonBak = !bakEc;
                    }
                    if (std::filesystem::exists(thumbDestPath, bakEc)) {
                        std::filesystem::remove(bakThumb, bakEc);
                        std::filesystem::rename(thumbDestPath, bakThumb, bakEc);
                        hasThumbBak = !bakEc;
                    }
                }

                std::filesystem::rename(tempPath, destPath, ec);
                placed = !ec;
                if (!placed) {
                    ec.clear();
                    std::filesystem::copy_file(tempPath, destPath, std::filesystem::copy_options::overwrite_existing, ec);
                    placed = !ec;
                    std::error_code rmEc;
                    std::filesystem::remove(tempPath, rmEc);
                }

                std::error_code statEc;
                if (!placed || !std::filesystem::is_regular_file(destPath, statEc) ||
                    std::filesystem::file_size(destPath, statEc) != written) {
                    if (placed) {
                        std::error_code rmFailEc;
                        std::filesystem::remove(destPath, rmFailEc);
                    }
                    if (isReDownload && hasAudioBak) {
                        std::error_code rstEc;
                        std::filesystem::rename(bakAudio, destPath, rstEc);
                        if (hasJsonBak) std::filesystem::rename(bakJson, sidecarDestPath, rstEc);
                        if (hasThumbBak) std::filesystem::rename(bakThumb, thumbDestPath, rstEc);
                    }
                    errorMsg = "Could not save the song to the SD card";
                    DebugLog::log("[youtube] Could not place %s (%d)", destPath.c_str(), ec.value());
                } else {
                    // Download video thumbnail to disk alongside the audio track
                    if (!track.thumbnailUrl.empty() && track.thumbnailUrl.rfind("file://", 0) != 0) {
                        try {
                            std::vector<std::uint8_t> thumbBytes;
                            {
                                std::lock_guard<std::mutex> lk(m_thumbMutex);
                                auto it = m_thumbnailCache.find(track.id);
                                if (it != m_thumbnailCache.end() && it->second) {
                                    std::lock_guard<std::mutex> innerLk(it->second->mutex);
                                    thumbBytes = it->second->bytes;
                                }
                            }
                            if (thumbBytes.empty()) {
                                thumbBytes = themeshop::http::getBytes(track.thumbnailUrl);
                            }
                            if (!thumbBytes.empty()) {
                                const std::string thumbTmp = thumbDestPath + ".tmp";
                                std::ofstream out(thumbTmp, std::ios::binary | std::ios::trunc);
                                if (out) {
                                    out.write(reinterpret_cast<const char*>(thumbBytes.data()), thumbBytes.size());
                                    out.close();
                                    std::error_code thEc;
                                    std::filesystem::remove(thumbDestPath, thEc);
                                    thEc.clear();
                                    std::filesystem::rename(thumbTmp, thumbDestPath, thEc);
                                    if (thEc)
                                        std::filesystem::remove(thumbTmp, thEc);
                                    DebugLog::log("[youtube] Saved thumbnail: %s (%zu bytes)", thumbDestPath.c_str(), thumbBytes.size());
                                }
                            }
                        } catch (const std::exception& thEx) {
                            DebugLog::log("[youtube] Failed to save thumbnail: %s", thEx.what());
                        }
                    }

                    // Write verifiable sidecar metadata
                    const bool sidecarOk = writeSidecar(destPath, track);
                    if (!sidecarOk) {
                        errorMsg = "Falha ao gravar metadados da música no cartão SD";
                        DebugLog::log("[youtube] writeSidecar failed for %s", destPath.c_str());
                        std::error_code rmEc;
                        std::filesystem::remove(destPath, rmEc);
                        std::filesystem::remove(thumbDestPath, rmEc);
                        if (isReDownload && hasAudioBak) {
                            std::error_code rstEc;
                            std::filesystem::rename(bakAudio, destPath, rstEc);
                            if (hasJsonBak) std::filesystem::rename(bakJson, sidecarDestPath, rstEc);
                            if (hasThumbBak) std::filesystem::rename(bakThumb, thumbDestPath, rstEc);
                        }
                    } else {
                        // Success: remove backups if any were created
                        if (isReDownload) {
                            std::error_code rmBakEc;
                            if (hasAudioBak) std::filesystem::remove(bakAudio, rmBakEc);
                            if (hasJsonBak) std::filesystem::remove(bakJson, rmBakEc);
                            if (hasThumbBak) std::filesystem::remove(bakThumb, rmBakEc);
                        }
                        success = true;
                    }
                }
            }
        } catch (const std::exception& ex) {
            errorMsg = ex.what();
            DebugLog::log("[youtube] Download failed: %s", ex.what());
            std::filesystem::remove(tempPath, ec);
        } catch (...) {
            errorMsg = "Erro desconhecido durante o download";
            std::filesystem::remove(tempPath, ec);
        }

        // H1 fix: Clear active download progress state under lock so syncResultsLocked()
        // unmarks row as downloading, while m_isDownloading stays true to protect
        // the finalization phase from concurrent downloads.
        {
            std::lock_guard<std::mutex> lk(m_tracksMutex);
            m_activeDownloadId.clear();
            m_activeDownloadProgress = 0.f;
        }

        // Rescan library on all outcomes (success and failure):
        // ensures search results flip from "downloading" to "downloaded" (success)
        // or re-enable the download button (failure).
        loadInstalledTracks();

        if (success) {
            // Confirm the finalized file is registered in the refreshed music library.
            // Check exact destination path first, and verify matching sourceId.
            std::lock_guard<std::mutex> lk(m_tracksMutex);
            for (const auto& item : m_library) {
                if (item.localFilePath == destPath && item.sourceId == track.id) {
                    registeredPath = item.localFilePath;
                    break;
                }
            }

            if (registeredPath.empty()) {
                success = false;
                errorMsg = "Música baixada mas não encontrada na biblioteca";
                DebugLog::log("[youtube] Track not found in library after scan: %s (%s)", track.id.c_str(), destPath.c_str());
            } else {
                destPath = registeredPath;
                if (onProgress) onProgress("Download concluído! (100%)", 1.0f);
                std::this_thread::sleep_for(std::chrono::milliseconds(450));
            }
        }

        if (onComplete) {
            onComplete(success, success ? destPath : "", errorMsg);
        }

        // Operation completely finished: release download ownership guard
        m_isDownloading.store(false);
    };

    submit(std::move(task));
    return true;
}

YouTubeClient::PreviewPhase YouTubeClient::thumbnailPhase(const std::string& videoId) const {
    if (videoId.empty())
        return PreviewPhase::Failed;
    std::lock_guard<std::mutex> lk(m_thumbMutex);
    auto it = m_thumbnailCache.find(videoId);
    if (it == m_thumbnailCache.end() || !it->second)
        return PreviewPhase::Idle;
    std::lock_guard<std::mutex> innerLk(it->second->mutex);
    return it->second->phase;
}

const nxui::Texture* YouTubeClient::thumbnailTexture(const std::string& videoId) const {
    if (videoId.empty())
        return nullptr;
    std::lock_guard<std::mutex> lk(m_thumbMutex);
    auto it = m_thumbnailCache.find(videoId);
    if (it == m_thumbnailCache.end() || !it->second)
        return nullptr;
    std::lock_guard<std::mutex> innerLk(it->second->mutex);
    if (it->second->phase != PreviewPhase::Ready || !it->second->texture.valid())
        return nullptr;
    return &it->second->texture;
}

void YouTubeClient::primeThumbnail(const std::string& videoId, const std::string& thumbnailUrl) {
    if (videoId.empty() || thumbnailUrl.empty())
        return;

    std::shared_ptr<PreviewState> state;
    {
        std::lock_guard<std::mutex> lk(m_thumbMutex);
        auto& entry = m_thumbnailCache[videoId];
        if (!entry) {
            entry = std::make_shared<PreviewState>();
        }
        state = entry;
        state->lastAccessed = ++m_accessCounter;
    }

    {
        std::lock_guard<std::mutex> innerLk(state->mutex);
        if (state->phase != PreviewPhase::Idle)
            return;
        state->phase = PreviewPhase::Loading;
    }

    auto fetchTask = [state, videoId, thumbnailUrl]() {
        try {
            std::vector<std::uint8_t> bytes;
            if (thumbnailUrl.rfind("file://", 0) == 0) {
                std::string filePath = thumbnailUrl.substr(7);
                std::ifstream f(filePath, std::ios::binary | std::ios::ate);
                if (f) {
                    auto size = f.tellg();
                    f.seekg(0, std::ios::beg);
                    bytes.resize(size);
                    f.read(reinterpret_cast<char*>(bytes.data()), size);
                }
            } else {
                bytes = themeshop::http::getBytes(thumbnailUrl);
            }

            std::lock_guard<std::mutex> innerLk(state->mutex);
            if (!bytes.empty()) {
                state->bytes = std::move(bytes);
                state->phase = PreviewPhase::Downloaded;
            } else {
                state->phase = PreviewPhase::Failed;
            }
        } catch (...) {
            std::lock_guard<std::mutex> innerLk(state->mutex);
            state->phase = PreviewPhase::Failed;
        }
    };

    submit(std::move(fetchTask));
}

void YouTubeClient::updateThumbnailTextures() {
    if (!m_gpu || !m_renderer)
        return;

    std::lock_guard<std::mutex> lk(m_thumbMutex);
    for (auto& pair : m_thumbnailCache) {
        auto& state = pair.second;
        if (!state) continue;

        std::lock_guard<std::mutex> innerLk(state->mutex);
        if (state->phase == PreviewPhase::Downloaded && !state->bytes.empty()) {
            nxui::Texture tex;
            bool ok = tex.loadFromMemory(*m_gpu, *m_renderer, state->bytes.data(), state->bytes.size(), 320);
            state->bytes.clear();
            state->bytes.shrink_to_fit();
            if (ok) {
                state->texture = std::move(tex);
                state->phase = PreviewPhase::Ready;
            } else {
                state->phase = PreviewPhase::Failed;
            }
        }
    }
}

void YouTubeClient::trimThumbnailCache(size_t maxItems) {
    std::lock_guard<std::mutex> lk(m_thumbMutex);
    if (m_thumbnailCache.size() <= maxItems)
        return;

    std::vector<std::pair<std::string, std::uint64_t>> entries;
    entries.reserve(m_thumbnailCache.size());
    for (const auto& pair : m_thumbnailCache) {
        if (pair.second) {
            entries.emplace_back(pair.first, pair.second->lastAccessed);
        }
    }

    std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
        return a.second < b.second; // oldest first
    });

    size_t toRemove = m_thumbnailCache.size() - maxItems;
    for (size_t i = 0; i < toRemove && i < entries.size(); ++i) {
        m_thumbnailCache.erase(entries[i].first);
    }
}
