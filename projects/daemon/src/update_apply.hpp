#pragma once
#include <string>
#include <vector>
#include <switchu/clean_obsolete.hpp>
#include <switchu/install_txn.hpp>
#include <switchu/sd_commit.hpp>

namespace switchu::daemon::update {

// Puts a staged launcher update in place, if the menu left one ready.
//
// Called once at boot, before the menu is launched: that is the only moment at
// which none of the files being replaced is open. Does nothing when there is no
// staged update, and gives up after a few failed attempts rather than delaying
// every boot. Returns whether the console should restart so the new daemon runs.
// Before any uninstall/update/menu work at boot: repair a pass or rollback
// interrupted by a power cut. False when the previous install could not be
// restored completely; the caller must not apply over it or start a menu.
bool recoverInterruptedUpdate();

bool applyStagedUpdate();

// The files an update replaced are kept in a rollback backup until the new menu
// has proven healthy (see boot_guard.hpp). These three manage that backup.
//
// True while a backup of a completed update is held.
bool backupPending();
// The new menu proved healthy: drop the backup and finish the post-acceptance
// cleanup. False when the cleanup could not complete; the acceptance record is
// already durable, so rollback stays disarmed and the next boot retries.
bool acceptUpdate();

// Retired-asset removal is recorded as product state, so it runs once per
// installation rather than re-hashing the same files at every boot.
inline bool cleanObsoleteRuntimeAssets(const std::string& cardRoot = "sdmc:/") {
    std::vector<std::string> problems;
    const bool ok = switchu::obsolete::cleanDecommissionedAssets(cardRoot, &problems);
    for (const auto& problem : problems)
        switchu::FileLog::log("[update] retired-asset cleanup problem: %s", problem.c_str());
    return ok;
}

// The retryable part of an accepted update. Runs the retired-asset sweep before
// the journal is dropped: while the journal still ends in A the next boot retries
// cleanup, and `pending()` is already false so the rollback is never rearmed.
inline bool resumeAcceptedCleanup(const std::string& backupRoot = switchu::install_txn::kUpdateBackupRoot,
                                  const std::string& cardRoot = "sdmc:/") {
    if (!switchu::install_txn::accepted(backupRoot))
        return true;
    if (!cleanObsoleteRuntimeAssets(cardRoot)) {
        switchu::FileLog::log("[update] accepted cleanup incomplete; retrying at the next boot");
        return false;
    }
    switchu::install_txn::resumeCleanup(backupRoot);
    return true;
}

// The new menu keeps failing: put the previous files back. True when every
// file was restored. The caller reboots afterwards.
bool rollbackUpdate();

} // namespace switchu::daemon::update
