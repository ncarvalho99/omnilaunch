#pragma once
#include <switchu/file_log.hpp>
#include <switchu/fs_remove.hpp>
#include <switchu/sd_commit.hpp>
#include <string>
#include <sys/stat.h>

namespace switchu::obsolete {

inline void cleanDecommissionedAssets(const std::string& cardRoot = "sdmc:/") {
    // Proprietary Wii U audio recordings decommissioned in 1.4.0
    const std::string wiiuSounds = cardRoot + "switch/OmniLaunch/sounds/wiiu";
    struct stat st {};
    if (stat(wiiuSounds.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
        switchu::FileLog::log("[update] removing decommissioned legacy runtime assets: %s", wiiuSounds.c_str());
        switchu::removeRecursive(wiiuSounds);
        switchu::commitSdCard("clean obsolete assets");
    }
}

} // namespace switchu::obsolete
