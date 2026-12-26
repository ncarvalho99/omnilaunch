#pragma once
// Removes the Wii U audio recordings that 1.4.1 stops distributing.
//
// Ownership is proven, not assumed. Each retired path is deleted only when its
// size AND SHA-256 match an identity derived from a verified official release
// archive (1.0.0 through 1.3.4, the eleven public releases that carried the
// recordings, all byte-identical). A same-name file the player put there is not
// ours and stays, and every removal failure is reported with path, phase and
// error instead of being discarded. Directories are removed only when empty.
#include <switchu/file_log.hpp>
#include <switchu/fs_remove.hpp>
#include <switchu/sd_commit.hpp>
#include <switchu/self_uninstall.hpp>
#include <switchu/sha256.hpp>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <filesystem>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace switchu::obsolete {

struct RetiredAsset {
    const char* relative;
    std::uint64_t bytes;
    const char* sha256;
};

// Source: OmniLaunch-1.3.4.zip (public release v1.3.4, SHA-256
// 419103bae9fd22fdb8dde4db6feb3683e6146db773c54d5d963940028a3846f6); the same
// 16 entries and digests occur in every public release from v1.0.0 to v1.3.4.
inline const RetiredAsset kRetired[] = {
    {"switch/OmniLaunch/sounds/wiiu/music/bg1.mp3", 6118674,
     "e114ae36ce5c35471b4d9406aed6fc2bff85936c060e73bed6d707b547267b6a"},
    {"switch/OmniLaunch/sounds/wiiu/music/bg2.mp3", 3889361,
     "0a28aea9e8053f2efdb7f375437fc6d5e0f42c8d852d905bc4a96c95e2c3c6f3"},
    {"switch/OmniLaunch/sounds/wiiu/music/bg3.mp3", 8976401,
     "0d4b1e831ba2ba2982a09daaeb672cfb2350696a2b8c3115817a558671cc30c0"},
    {"switch/OmniLaunch/sounds/wiiu/music/bg4.mp3", 6093617,
     "8642145baa2333d70f66c18d0cc432958ddbe60b660afd616ec603182724b700"},
    {"switch/OmniLaunch/sounds/wiiu/sfx/activation.wav", 57120,
     "6fd5ae92b66f70df09927562713ee68584dd6d7a48bde916430bb8f25b37c7a0"},
    {"switch/OmniLaunch/sounds/wiiu/sfx/confirm.wav", 57120,
     "6fd5ae92b66f70df09927562713ee68584dd6d7a48bde916430bb8f25b37c7a0"},
    {"switch/OmniLaunch/sounds/wiiu/sfx/hide_modal.wav", 32722,
     "2058e684fea89106288c59d5f78b8019abc64400f5ae6d4e4c531a28ba7b2d4e"},
    {"switch/OmniLaunch/sounds/wiiu/sfx/launch_game.wav", 133382,
     "9758764c30e60e26c78dbc0c07bbbf57ab13b5aeb4f53b7ca6c21eb4597f8677"},
    {"switch/OmniLaunch/sounds/wiiu/sfx/navigation.wav", 1062,
     "a11f9de339415c080639242477f92ec1b0e63e3bc4f668be44bb293f5bfc2251"},
    {"switch/OmniLaunch/sounds/wiiu/sfx/show_modal.wav", 87284,
     "c90b5376ade23d176101b1e549a165913e52ece800414ef4d1a95180d54ed267"},
    {"switch/OmniLaunch/sounds/wiiu/sfx/slider_down.wav", 6316,
     "ef5e3155c977530274f891264e68a46f6d7d84ee8ded58af49d50b8faaf688c8"},
    {"switch/OmniLaunch/sounds/wiiu/sfx/slider_up.wav", 4028,
     "fb768eee2e8cf7398874db0f92845272c5704780bf186640bd2182c651abfb87"},
    {"switch/OmniLaunch/sounds/wiiu/sfx/tab_transition.wav", 6584,
     "c1b7f9625cc1348a407e00541f1a9f60e4aca0dfd4ab372c011ae6c78b7aa317"},
    {"switch/OmniLaunch/sounds/wiiu/sfx/toggle_off.wav", 6316,
     "ef5e3155c977530274f891264e68a46f6d7d84ee8ded58af49d50b8faaf688c8"},
    {"switch/OmniLaunch/sounds/wiiu/sfx/toggle_on.wav", 4028,
     "fb768eee2e8cf7398874db0f92845272c5704780bf186640bd2182c651abfb87"},
    {"switch/OmniLaunch/sounds/wiiu/sfx/volume.wav", 51046,
     "cb74254f16b92727eec2fe90af784abfac93d1ddfa208c3e5a6f1c79a347f9ce"},
};

// Deletes only files matching a recorded identity. Returns false when at least
// one removal or directory cleanup failed; `problems` receives one entry per
// failure as "phase|path|error" so the caller can log and retry.
#if !defined(__SWITCH__) || defined(SWITCHU_TEST)
// Host tests replace the table with a synthetic asset whose bytes they own, so
// the ownership rule itself (size + digest) is what gets exercised.
inline const RetiredAsset* g_retiredOverride = nullptr;
inline std::size_t g_retiredOverrideCount = 0;
#endif

inline bool cleanDecommissionedAssets(const std::string& cardRoot = "sdmc:/",
                                      std::vector<std::string>* problems = nullptr) {
    // A completed sweep leaves a marker so later boots do not re-hash the large
    // files a player keeps under these names. The marker is product state and a
    // full uninstall removes it with the rest of config/.
    const std::string marker = cardRoot + switchu::self_uninstall::kRelObsoleteMarker;
    struct stat markerInfo {};
    if (stat(marker.c_str(), &markerInfo) == 0) return true;

    const RetiredAsset* table = kRetired;
    std::size_t count = sizeof(kRetired) / sizeof(kRetired[0]);
#if !defined(__SWITCH__) || defined(SWITCHU_TEST)
    if (g_retiredOverride) {
        table = g_retiredOverride;
        count = g_retiredOverrideCount;
    }
#endif
    bool ok = true;
    bool removedAny = false;
    for (std::size_t index = 0; index < count; ++index) {
        const RetiredAsset& asset = table[index];
        const std::string full = cardRoot + asset.relative;
        struct stat info {};
        if (stat(full.c_str(), &info) != 0) {
            if (errno == ENOENT) continue;
            ok = false;
            if (problems) problems->push_back("stat|" + full + "|" + std::strerror(errno));
            continue;
        }
        if (!S_ISREG(info.st_mode) || static_cast<std::uint64_t>(info.st_size) != asset.bytes) {
            switchu::FileLog::log("[update] retired path kept (unknown ownership): %s", full.c_str());
            continue;
        }
        std::string digest;
        if (!switchu::sha256::fileDigest(full, &digest, nullptr)) {
            ok = false;
            if (problems) problems->push_back("hash|" + full + "|unreadable");
            continue;
        }
        if (digest != asset.sha256) {
            switchu::FileLog::log("[update] retired path kept (modified by the player): %s", full.c_str());
            continue;
        }
#if !defined(__SWITCH__) || defined(SWITCHU_TEST)
        const bool removeFaulted = switchu::g_fsRemoveFaultHook && switchu::g_fsRemoveFaultHook(full);
#else
        const bool removeFaulted = false;
#endif
        if (removeFaulted || std::remove(full.c_str()) != 0) {
            ok = false;
            if (problems) problems->push_back("remove|" + full + "|" + std::strerror(errno));
            switchu::FileLog::log("[update] failed to remove retired asset %s: %s", full.c_str(),
                                   std::strerror(errno));
            continue;
        }
        removedAny = true;
    }

    // Empty directories only: rmdir refuses a non-empty one, which is exactly
    // the guarantee wanted for a folder the player keeps their own files in.
    const char* dirs[] = {
        "switch/OmniLaunch/sounds/wiiu/music",
        "switch/OmniLaunch/sounds/wiiu/sfx",
        "switch/OmniLaunch/sounds/wiiu",
    };
    for (const char* dir : dirs) {
        const std::string full = cardRoot + dir;
        // Emptiness is read from the directory itself. The console maps a
        // non-empty rmdir to EIO, not ENOTEMPTY, so the errno cannot decide this:
        // a player file kept under sounds/wiiu would look like a permanent failure.
        DIR* handle = opendir(full.c_str());
        if (!handle) {
            if (errno == ENOENT) continue;
            ok = false;
            if (problems) problems->push_back("opendir|" + full + "|" + std::strerror(errno));
            continue;
        }
        bool empty = true;
        while (const dirent* entry = readdir(handle)) {
            if (std::strcmp(entry->d_name, ".") == 0 || std::strcmp(entry->d_name, "..") == 0)
                continue;
            empty = false;
            break;
        }
        closedir(handle);
        if (!empty) continue;
        if (rmdir(full.c_str()) != 0 && errno != ENOENT) {
            ok = false;
            if (problems) problems->push_back("rmdir|" + full + "|" + std::strerror(errno));
        }
    }

    if (removedAny) {
        switchu::FileLog::log("[update] purged retired legacy Wii U audio files");
        if (!switchu::commitSdCard("clean retired audio")) {
            ok = false;
            if (problems) problems->push_back("commit|" + cardRoot + "|commit failed");
        }
    }
    // Recorded only after a complete pass, so a failure stays retryable at the
    // next boot instead of being forgotten.
    if (ok) {
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(marker).parent_path(), ec);
        std::FILE* f = std::fopen(marker.c_str(), "wb");
        if (!f || std::fclose(f) != 0) {
            ok = false;
            if (problems) problems->push_back("marker|" + marker + "|write failed");
        } else if (!switchu::commitSdCard("record retired-asset sweep")) {
            ok = false;
            if (problems) problems->push_back("marker|" + marker + "|commit failed");
        }
    }
    return ok;
}

} // namespace switchu::obsolete
