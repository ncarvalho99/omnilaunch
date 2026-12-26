#pragma once
#include <switchu/file_log.hpp>
#include <switchu/fs_remove.hpp>
#include <switchu/sd_commit.hpp>
#include <string>
#include <sys/stat.h>

namespace switchu::obsolete {

inline void cleanDecommissionedAssets(const std::string& cardRoot = "sdmc:/") {
    // Exact 16 legacy Wii U audio files from 1.3.4 decommissioned for public distribution
    static const char* const kRetiredFiles[] = {
        "switch/OmniLaunch/sounds/wiiu/music/bg1.mp3",
        "switch/OmniLaunch/sounds/wiiu/music/bg2.mp3",
        "switch/OmniLaunch/sounds/wiiu/music/bg3.mp3",
        "switch/OmniLaunch/sounds/wiiu/music/bg4.mp3",
        "switch/OmniLaunch/sounds/wiiu/sfx/activation.wav",
        "switch/OmniLaunch/sounds/wiiu/sfx/confirm.wav",
        "switch/OmniLaunch/sounds/wiiu/sfx/hide_modal.wav",
        "switch/OmniLaunch/sounds/wiiu/sfx/launch_game.wav",
        "switch/OmniLaunch/sounds/wiiu/sfx/navigation.wav",
        "switch/OmniLaunch/sounds/wiiu/sfx/show_modal.wav",
        "switch/OmniLaunch/sounds/wiiu/sfx/slider_down.wav",
        "switch/OmniLaunch/sounds/wiiu/sfx/slider_up.wav",
        "switch/OmniLaunch/sounds/wiiu/sfx/tab_transition.wav",
        "switch/OmniLaunch/sounds/wiiu/sfx/toggle_off.wav",
        "switch/OmniLaunch/sounds/wiiu/sfx/toggle_on.wav",
        "switch/OmniLaunch/sounds/wiiu/sfx/volume.wav"
    };

    bool removedAny = false;
    for (const char* rel : kRetiredFiles) {
        const std::string full = cardRoot + rel;
        struct stat st {};
        if (stat(full.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
            if (std::remove(full.c_str()) == 0) {
                removedAny = true;
            }
        }
    }
    // Clean up empty directories if they are now empty
    rmdir((cardRoot + "switch/OmniLaunch/sounds/wiiu/music").c_str());
    rmdir((cardRoot + "switch/OmniLaunch/sounds/wiiu/sfx").c_str());
    rmdir((cardRoot + "switch/OmniLaunch/sounds/wiiu").c_str());

    if (removedAny) {
        switchu::FileLog::log("[update] purged retired legacy Wii U audio files");
        switchu::commitSdCard("clean retired audio");
    }
}

} // namespace switchu::obsolete
