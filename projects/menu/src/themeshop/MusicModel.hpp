#pragma once

// Pure data model of the Music tab: no nxui, no I/O, so the host tests can
// build it. Nothing here claims a capability the track does not really have.

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

namespace music {

// Which list the grid shows. Library and Recent are views of the songs on the
// SD card; Results is the last online search and survives switching away.
enum class Collection { Library = 0, Results = 1, Recent = 2 };
constexpr int kCollectionCount = 3;

struct TrackItem {
    std::string id;            // YouTube video id, or "local:<file>" for a song on the card
    std::string title;
    std::string author;        // empty when unknown (local files carry none)
    std::string duration;      // "m:ss" from the search backend; empty for local files
    std::string thumbnailUrl;
    std::string streamUrl;
    bool isDownloaded = false;
    bool isDownloading = false;
    float downloadProgress = 0.0f;
    std::string localFilePath;
    std::string statusText;
    std::string sourceId;         // video id recorded next to a downloaded file; empty for older files
    std::uint64_t sizeBytes = 0;  // real size of the local file, 0 when not on the card
    std::int64_t modifiedAt = 0;  // local file mtime (seconds), 0 = unknown
};

// Where a track can be played from. Only LocalFile is implemented: the others
// are the contract a future, separately authorised source would fill in.
enum class PlaybackSource {
    LocalFile,
    OfficialEmbeddedPlayer,
    AuthorizedAudioStream,
    AuthorizedVideoStream,
    Unavailable,
};

struct PlaybackCapabilities {
    PlaybackSource source = PlaybackSource::Unavailable;
    bool canPlay = false;
    bool canPause = false;
    bool canSeek = false;
    bool canDownload = false;
    bool canRemove = false;
};

inline bool validVideoId(const std::string& id) {
    if (id.empty() || id.size() > 64)
        return false;
    for (unsigned char c : id)
        if (!(std::isalnum(c) || c == '-' || c == '_'))
            return false;
    return true;
}

// A YouTube video id is exactly 11 characters from [A-Za-z0-9_-].
inline bool isYouTubeVideoId(const std::string& id) {
    return id.size() == 11 && validVideoId(id);
}

inline std::string sidecarPath(const std::string& audioPath) {
    const std::size_t dot = audioPath.find_last_of('.');
    if (dot != std::string::npos)
        return audioPath.substr(0, dot) + ".json";
    return audioPath + ".json";
}

inline bool isValidMp3Header(const unsigned char* data, std::size_t size) {
    if (!data || size < 4)
        return false;
    // ID3v2 container: "ID3"
    if (data[0] == 'I' && data[1] == 'D' && data[2] == '3') {
        if (size >= 10) {
            // Synchsafe size bytes 6..9 must each have MSB == 0
            if ((data[6] & 0x80) != 0 || (data[7] & 0x80) != 0 ||
                (data[8] & 0x80) != 0 || (data[9] & 0x80) != 0) {
                return false;
            }
        }
        return true;
    }
    // MPEG audio sync frame: 11 bits of 1s (0xFF, then top 3 bits == 111)
    if (data[0] == 0xFF && (data[1] & 0xE0) == 0xE0) {
        const unsigned char layer = (data[1] >> 1) & 0x03;
        // In MPEG audio standard: layer 1 is Layer III (MP3), 2 is Layer II, 3 is Layer I, 0 is reserved
        if (layer == 1)
            return true;
    }
    return false;
}

inline bool isValidAudioHeader(const unsigned char* data, std::size_t size) {
    if (!data || size < 4)
        return false;
    if (isValidMp3Header(data, size))
        return true;
    // Ogg container: "OggS"
    if (data[0] == 'O' && data[1] == 'g' && data[2] == 'g' && data[3] == 'S')
        return true;
    // RIFF WAV container: "RIFF" .... "WAVE"
    if (size >= 12 && data[0] == 'R' && data[1] == 'I' && data[2] == 'F' && data[3] == 'F') {
        if (data[8] == 'W' && data[9] == 'A' && data[10] == 'V' && data[11] == 'E')
            return true;
    }
    return false;
}

inline bool isValidMp3File(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    unsigned char buf[16] = {0};
    in.read(reinterpret_cast<char*>(buf), sizeof(buf));
    const std::streamsize n = in.gcount();
    if (n < 4)
        return false;
    return isValidMp3Header(buf, static_cast<std::size_t>(n));
}

inline bool isValidAudioFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    unsigned char buf[16] = {0};
    in.read(reinterpret_cast<char*>(buf), sizeof(buf));
    const std::streamsize n = in.gcount();
    if (n < 4)
        return false;
    return isValidAudioHeader(buf, static_cast<std::size_t>(n));
}

inline bool isLocalId(const std::string& id) {
    return id.rfind("local:", 0) == 0;
}

// The UI derives its buttons from this, never from a bare "can play" flag.
inline PlaybackCapabilities capabilitiesFor(const TrackItem& t) {
    PlaybackCapabilities c;
    if (t.isDownloaded && !t.localFilePath.empty()) {
        c.source = PlaybackSource::LocalFile;
        c.canPlay = true;
        c.canPause = true;
        c.canRemove = true;
        c.canSeek = false; // AudioManager has no seek
    }
    c.canDownload = !t.isDownloaded && !t.isDownloading && !t.id.empty() && !isLocalId(t.id);
    return c;
}

// "m:ss" or "h:mm:ss" -> seconds; 0 when absent, malformed or "0:00".
inline int durationSeconds(const std::string& text) {
    std::vector<int> parts;
    int cur = 0;
    bool any = false;
    for (char c : text) {
        if (c >= '0' && c <= '9') {
            cur = cur * 10 + (c - '0');
            any = true;
            if (cur > 359999)
                return 0;
        } else if (c == ':') {
            if (!any)
                return 0;
            parts.push_back(cur);
            cur = 0;
            any = false;
        } else {
            return 0;
        }
    }
    if (!any)
        return 0;
    parts.push_back(cur);
    if (parts.size() == 2)
        return parts[0] * 60 + parts[1];
    if (parts.size() == 3)
        return parts[0] * 3600 + parts[1] * 60 + parts[2];
    return 0;
}

// The backend encodes at 192 kbit/s: 24000 bytes per second. An estimate only,
// and the UI labels it as one. 0 when the duration is unknown.
constexpr std::uint64_t kEstimatedBytesPerSecond = 24000ULL;

inline std::uint64_t estimatedDownloadBytes(const std::string& duration) {
    const int s = durationSeconds(duration);
    return s > 0 ? static_cast<std::uint64_t>(s) * kEstimatedBytesPerSecond : 0;
}

// "3:05" / "1:02:03"; negative or unknown time reads "--:--".
inline std::string formatClock(double seconds) {
    // Anything past 99:59:59 is not a song length: show it as unknown.
    if (!(seconds >= 0.0) || seconds > 359999.0)
        return "--:--";
    const int total = static_cast<int>(seconds);
    const int h = total / 3600;
    const int m = (total / 60) % 60;
    const int s = total % 60;
    char buf[48];
    if (h > 0)
        std::snprintf(buf, sizeof(buf), "%d:%02d:%02d", h, m, s);
    else
        std::snprintf(buf, sizeof(buf), "%d:%02d", m, s);
    return buf;
}

inline int indexOfId(const std::vector<TrackItem>& v, const std::string& id) {
    if (id.empty())
        return -1;
    for (std::size_t i = 0; i < v.size(); ++i)
        if (v[i].id == id)
            return static_cast<int>(i);
    return -1;
}

// The selected row after the list was replaced: same id when it is still there,
// otherwise the first row. -1 for an empty list.
inline int resolveSelection(const std::vector<TrackItem>& v, const std::string& selectedId) {
    if (v.empty())
        return -1;
    const int i = indexOfId(v, selectedId);
    return i >= 0 ? i : 0;
}

// One entry per id, first occurrence wins, empty ids dropped.
inline void dedupeById(std::vector<TrackItem>& items) {
    std::vector<TrackItem> out;
    out.reserve(items.size());
    for (auto& it : items) {
        if (it.id.empty() || indexOfId(out, it.id) >= 0)
            continue;
        out.push_back(std::move(it));
    }
    items = std::move(out);
}

// Newest file first; ties and unknown times fall back to the title.
inline std::vector<TrackItem> recentOrder(std::vector<TrackItem> library) {
    std::stable_sort(library.begin(), library.end(), [](const TrackItem& a, const TrackItem& b) {
        if (a.modifiedAt != b.modifiedAt)
            return a.modifiedAt > b.modifiedAt;
        return a.title < b.title;
    });
    return library;
}

// "Recent" only means something when the card gave real timestamps.
inline bool hasReliableTimestamps(const std::vector<TrackItem>& library) {
    return std::any_of(library.begin(), library.end(),
                       [](const TrackItem& t) { return t.modifiedAt > 0; });
}

// A path is ours to delete only when it is a plain file directly inside the
// music folder.
inline bool isInsideMusicDir(const std::string& path, const std::string& dir) {
    const std::string prefix = dir + "/";
    if (path.size() <= prefix.size() || path.compare(0, prefix.size(), prefix) != 0)
        return false;
    const std::string name = path.substr(prefix.size());
    // One plain file name: no separators, and not the "." / ".." path components.
    // A name that merely contains dots ("A...B.mp3") is a legitimate song.
    return name.find('/') == std::string::npos && name.find('\\') == std::string::npos
        && name != "." && name != "..";
}

} // namespace music
