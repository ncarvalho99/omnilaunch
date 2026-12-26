#pragma once
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace switchu {

#if !defined(__SWITCH__) || defined(SWITCHU_TEST)
// Fault injection hook for regression testing failure conditions (host only)
inline bool (*g_fsRemoveFaultHook)(const std::string& path) = nullptr;
#endif

// Delete a file or a whole directory tree from the SD card.
//
// Written against POSIX rather than std::filesystem::remove_all, which is what
// theme deletion used and which does not work here: libstdc++ walks the tree
// with openat/fdopendir when it can, and fsdev provides neither for its device
// paths. remove_all then reports an error nobody was reading, the folder stayed
// on the card, and a player who removed a live wallpaper got the space back
// only in the list, never on the card.
//
// failedPath, when given, receives the first path that could not be removed --
// the caller has the logger, this does not.
// removedCount, when given, is incremented once per file and once per directory
// actually removed, so a caller can drive a progress bar from another thread.
inline bool removeRecursive(const std::string& path, std::string* failedPath = nullptr,
                            std::atomic<std::uint64_t>* removedCount = nullptr) {
#if !defined(__SWITCH__) || defined(SWITCHU_TEST)
    if (g_fsRemoveFaultHook && g_fsRemoveFaultHook(path)) {
        if (failedPath && failedPath->empty()) *failedPath = path;
        return false;
    }
#endif

    struct stat st {};
    if (stat(path.c_str(), &st) != 0) {
        // Already gone is the outcome asked for.
        if (errno == ENOENT)
            return true;
        if (failedPath && failedPath->empty()) *failedPath = path;
        return false;
    }

    if (!S_ISDIR(st.st_mode)) {
        chmod(path.c_str(), 0666);
        if (std::remove(path.c_str()) == 0 || errno == ENOENT) {
            if (removedCount) removedCount->fetch_add(1, std::memory_order_relaxed);
            return true;
        }
        if (failedPath && failedPath->empty()) *failedPath = path;
        return false;
    }

    DIR* dir = opendir(path.c_str());
    if (!dir) {
        if (failedPath && failedPath->empty()) *failedPath = path;
        return false;
    }

    bool allChildrenRemoved = true;
    while (const dirent* entry = readdir(dir)) {
        const char* name = entry->d_name;
        if (std::strcmp(name, ".") == 0 || std::strcmp(name, "..") == 0)
            continue;
        std::string child = path;
        if (!child.empty() && child.back() != '/')
            child.push_back('/');
        child += name;
        if (!removeRecursive(child, failedPath, removedCount)) {
            allChildrenRemoved = false;
            // Robust cleanup: continue processing siblings even after one child deletion fails
        }
    }
    closedir(dir);

    if (!allChildrenRemoved)
        return false;

    chmod(path.c_str(), 0777);
    if (rmdir(path.c_str()) == 0 || errno == ENOENT) {
        if (removedCount) removedCount->fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    if (failedPath && failedPath->empty()) *failedPath = path;
    return false;
}

} // namespace switchu
