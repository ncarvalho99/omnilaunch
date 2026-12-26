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
//
// The roots exist so the host suite drives this function itself against a fixture
// tree; the daemon calls it with the defaults.
bool acceptUpdate(const std::string& backupRoot = switchu::install_txn::kUpdateBackupRoot,
                  const std::string& cardRoot = "sdmc:/");

// Retired-asset removal is recorded as product state, so it runs once per
// installation rather than re-hashing the same files at every boot.
inline bool cleanObsoleteRuntimeAssets(const std::string& cardRoot = "sdmc:/") {
    std::vector<std::string> problems;
    const bool ok = switchu::obsolete::cleanDecommissionedAssets(cardRoot, &problems);
    for (const auto& problem : problems)
        switchu::FileLog::log("[update] retired-asset cleanup problem: %s", problem.c_str());
    return ok;
}

// Boot-time reconciliation of an accepted update.
//
// The backup and journal are dropped as soon as A is durable, so a later update
// never appends a fresh pass to an accepted journal (which would leave the old
// backup in place and let a rollback restore two versions at once). Retrying the
// retired-asset sweep therefore cannot depend on that journal: it is driven by
// its own product marker, so it runs each boot until it completes.
inline bool resumeAcceptedCleanup(const std::string& backupRoot = switchu::install_txn::kUpdateBackupRoot,
                                  const std::string& cardRoot = "sdmc:/") {
    bool backupSettled = true;
    if (switchu::install_txn::accepted(backupRoot))
        backupSettled = switchu::install_txn::resumeCleanup(backupRoot);
    const bool sweepDone = cleanObsoleteRuntimeAssets(cardRoot);
    if (!backupSettled)
        switchu::FileLog::log("[update] accepted backup could not be removed; no new pass may start");
    return backupSettled && sweepDone;
}

// The new menu keeps failing: put the previous files back. True when every
// file was restored. The caller reboots afterwards.
bool rollbackUpdate();

} // namespace switchu::daemon::update
