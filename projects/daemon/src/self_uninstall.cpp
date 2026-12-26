#include "self_uninstall.hpp"

#include <switchu/file_log.hpp>
#include <switchu/fs_remove.hpp>
#include <switchu/sd_commit.hpp>
#include <switchu/self_uninstall.hpp>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <sys/stat.h>

#if defined(__SWITCH__)
#include <switch.h>
#endif

namespace switchu::daemon::self_uninstall {
namespace {

bool inspectRegularFile(const char* path, bool& exists) {
    struct stat info {};
    #if defined(_WIN32)
    if (stat(path, &info) != 0) {
    #else
    if (lstat(path, &info) != 0) {
    #endif
        exists = false;
        return errno == ENOENT;
    }
    exists = true;
    return S_ISREG(info.st_mode);
}

bool requestIsValid(const std::string& path) {
    using namespace switchu::self_uninstall;

    std::FILE* request = std::fopen(path.c_str(), "rb");
    if (!request)
        return false;
    char contents[sizeof(kRequestContents)]{};
    const size_t expectedSize = sizeof(kRequestContents) - 1;
    const size_t read = std::fread(contents, 1, expectedSize, request);
    const bool atEnd = std::fgetc(request) == EOF && std::ferror(request) == 0;
    std::fclose(request);
    return read == expectedSize && atEnd
        && std::memcmp(contents, kRequestContents, expectedSize) == 0;
}

bool sameFile(const std::string& a, const std::string& b) {
    std::FILE* fa = std::fopen(a.c_str(), "rb");
    if (!fa) return false;
    std::FILE* fb = std::fopen(b.c_str(), "rb");
    if (!fb) { std::fclose(fa); return false; }
    bool same = true;
    char ba[4096], bb[4096];
    while (same) {
        const size_t na = std::fread(ba, 1, sizeof(ba), fa);
        const size_t nb = std::fread(bb, 1, sizeof(bb), fb);
        same = (na == nb) && (std::memcmp(ba, bb, na) == 0);
        if (na == 0 || na < sizeof(ba)) break;
    }
    std::fclose(fa);
    std::fclose(fb);
    return same;
}

// Durable transaction journal state stored inside cleanup authority
struct JournalState {
    bool valid = false;
    int attempts = 0;
    std::string buildId;
};

JournalState readJournal(const std::string& journalPath) {
    using namespace switchu::self_uninstall;
    JournalState js{};
    std::ifstream in(journalPath);
    if (!in.is_open())
        return js;

    std::string line;
    if (!std::getline(in, line))
        return js;

    // Check magic header
    const std::string expectedMagic = "OmniLaunch uninstall journal v1";
    if (line.size() >= expectedMagic.size() && line.substr(0, expectedMagic.size()) == expectedMagic) {
        js.valid = true;
    } else {
        return js;
    }

    while (std::getline(in, line)) {
        if (line.rfind("attempts=", 0) == 0) {
            js.attempts = std::atoi(line.c_str() + 9);
        } else if (line.rfind("build_id=", 0) == 0) {
            js.buildId = line.substr(9);
        }
    }
    return js;
}

bool writeJournal(const std::string& journalPath, const JournalState& js) {
    using namespace switchu::self_uninstall;
#if !defined(__SWITCH__) || defined(SWITCHU_TEST)
    if (g_journalWriteFaultHook && g_journalWriteFaultHook()) return false;
#endif
    const std::string tmpPath = journalPath + ".tmp";
    std::ofstream out(tmpPath, std::ios::trunc | std::ios::binary);
    if (!out.is_open()) return false;
    out << kJournalMagic;
    out << "attempts=" << js.attempts << "\n";
    if (!js.buildId.empty()) {
        out << "build_id=" << js.buildId << "\n";
    }
    out.flush();
    const bool ok = out.good();
    out.close();
    if (!ok) {
        std::remove(tmpPath.c_str());
        return false;
    }
    if (!switchu::commitSdCard("write journal tmp")) {
        std::remove(tmpPath.c_str());
        return false;
    }
    if (std::rename(tmpPath.c_str(), journalPath.c_str()) != 0) {
        std::remove(tmpPath.c_str());
        return false;
    }
    return switchu::commitSdCard("commit journal rename");
}

// Disables or removes the cleanup authority override directory (0100000000001000)
bool disableOrRemoveAuthority(const std::string& overrideDir) {
    const std::string exefs = overrideDir + "/exefs.nsp";
    const std::string disabled = overrideDir + "/exefs.nsp.disabled";
    const std::string journal = overrideDir + "/uninstall.journal";

    // 1. Remove or disable exefs.nsp FIRST
    std::remove(exefs.c_str());
    struct stat st {};
    if (stat(exefs.c_str(), &st) == 0) {
        std::rename(exefs.c_str(), disabled.c_str());
    }
    switchu::commitSdCard("disable authority");

    const bool exefsGone = (stat(exefs.c_str(), &st) != 0 && errno == ENOENT);

    // 2. Delete journal ONLY AFTER authority is confirmed gone
    if (exefsGone) {
        std::remove(journal.c_str());
        std::remove(disabled.c_str());
        switchu::removeRecursive(overrideDir);
        switchu::commitSdCard("authority purge");
    }

    return exefsGone;
}

// Restores user's Homebrew Menu safely across all known loader variants
bool restorePlayerHbmenu(const std::string& root) {
    using namespace switchu::self_uninstall;
    const std::string hbmenu = joinRoot(root, kRelHbmenu);
    std::string backup = joinRoot(root, kRelHbmenuBackup);
    const std::string backupPrev = backup + ".prev";
    const std::string parked = joinRoot(root, kRelHbmenuParked);
    const std::string tmp = hbmenu + ".omnilaunch-tmp";
    const std::string loader = joinRoot(root, kRelLoaderNro);
    const std::string standaloneLoader = joinRoot(root, kRelStandaloneLoaderNro);

    struct stat info {};
    // If backup is missing but .prev exists, restore from .prev
    if (stat(backup.c_str(), &info) != 0 && stat(backupPrev.c_str(), &info) == 0) {
        std::rename(backupPrev.c_str(), backup.c_str());
    }
    if (stat(tmp.c_str(), &info) == 0)
        std::remove(tmp.c_str());

    if (stat(backup.c_str(), &info) != 0) {
        // No backup file. Clean up parked loader if any
        if (stat(parked.c_str(), &info) == 0)
            std::remove(parked.c_str());
        return true;
    }

    const bool hbmenuExists = (stat(hbmenu.c_str(), &info) == 0);

    // Case 1: hbmenu already exists and is identical to backup
    if (hbmenuExists && sameFile(hbmenu, backup)) {
        switchu::FileLog::log("[uninstall] hbmenu.nro already matches original backup; cleaning backup file");
        std::remove(backup.c_str());
        std::remove(backupPrev.c_str());
        std::remove(parked.c_str());
        return true;
    }

    // Case 2: hbmenu does not exist
    if (!hbmenuExists) {
        std::remove(parked.c_str());
        const bool ok = (std::rename(backup.c_str(), hbmenu.c_str()) == 0);
        std::remove(backupPrev.c_str());
        switchu::FileLog::log("[uninstall] hbmenu.nro restored from backup: %s", ok ? "ok" : "FAIL");
        return ok;
    }

    // Case 3: hbmenu exists and matches our loader
    const bool isOurLoader = sameFile(hbmenu, loader) || sameFile(hbmenu, standaloneLoader);
    if (isOurLoader) {
        std::remove(parked.c_str());
        if (std::rename(hbmenu.c_str(), parked.c_str()) != 0) {
            switchu::FileLog::log("[uninstall] failed to park current loader hbmenu");
            return false;
        }
        const bool ok = (std::rename(backup.c_str(), hbmenu.c_str()) == 0);
        if (ok) {
            std::remove(parked.c_str());
            std::remove(backupPrev.c_str());
            switchu::FileLog::log("[uninstall] hbmenu.nro restored over loader: ok");
            return true;
        } else {
            // Restore parked loader
            std::rename(parked.c_str(), hbmenu.c_str());
            switchu::FileLog::log("[uninstall] hbmenu.nro restore failed; reverted loader");
            return false;
        }
    }

    // Case 4: hbmenu exists and is a custom user-installed hbmenu or divergent loader.
    // Critical safety invariant: PRESERVE user's active hbmenu AND PRESERVE backup!
    switchu::FileLog::log("[uninstall] custom or divergent hbmenu.nro preserved; backup retained");
    std::remove(parked.c_str());
    return true;
}

} // namespace

StagedRequestResult applyStagedRequest(const std::string& root, ExecutionStats* stats) {
    using namespace switchu::self_uninstall;

    const std::string requestFile = joinRoot(root, kRelRequest);
    const std::string overrideDir = joinRoot(root, kRelOverrideDirectory);
    const std::string journalFile = joinRoot(root, kRelJournal);
    const std::string residualFile = joinRoot(root, kRelResidualReport);

    bool requestExists = false;
    const bool requestRegular = inspectRegularFile(requestFile.c_str(), requestExists);

    bool journalExists = false;
    struct stat stJrn {};
    if (stat(journalFile.c_str(), &stJrn) == 0 && S_ISREG(stJrn.st_mode)) {
        journalExists = true;
    }

    if (!requestExists && !journalExists) {
        return StagedRequestResult::None;
    }

    JournalState journal{};
    if (journalExists) {
        journal = readJournal(journalFile);
        if (!journal.valid) {
            switchu::FileLog::log("[uninstall] torn journal detected; recovering and continuing purge");
            journal.valid = true;
            journal.attempts = 2; // proceed to finish and avoid abandoning uninstall in progress
        }
    } else {
        if (!requestRegular || !requestIsValid(requestFile)) {
            switchu::FileLog::log("[uninstall] invalid or malformed request file rejected");
            std::remove(requestFile.c_str());
            return StagedRequestResult::None;
        }

        // CRASH-CONSISTENT ORDER:
        // 1. Write journal inside cleanup authority FIRST
        journal.valid = true;
        journal.attempts = 0;
        journal.buildId = "1.4.1";
        if (!writeJournal(journalFile, journal) || !switchu::commitSdCard("write uninstall journal")) {
            switchu::FileLog::log("[uninstall] CRITICAL: could not write journal to SD; failing open");
            std::remove(requestFile.c_str());
            disableOrRemoveAuthority(overrideDir);
            switchu::commitSdCard("uninstall fail-open commit");
            if (stats) stats->failedItems++;
            return StagedRequestResult::AppliedWithResiduals;
        }

        // 2. Consume request file SECOND so it can never be replayed by older/future installs
        std::remove(requestFile.c_str());
        switchu::commitSdCard("consume uninstall request");
        switchu::FileLog::log("[uninstall] staged request consumed into transaction journal");
    }

    // Loop prevention: bound retries
    constexpr int kMaxAttempts = 3;

    if (journal.attempts >= kMaxAttempts) {
        switchu::FileLog::log("[uninstall] maximum cleanup attempts reached (%d); finishing with residuals",
                              journal.attempts);

        // Fail-open: disable override so user can boot stock HOME menu without infinite loops
        disableOrRemoveAuthority(overrideDir);
        switchu::commitSdCard("uninstall final residual commit");

        if (stats) stats->failedItems++;
        return StagedRequestResult::AppliedWithResiduals;
    }

    journal.attempts++;
    writeJournal(journalFile, journal);
    switchu::commitSdCard("increment uninstall attempt");

    switchu::FileLog::log("[uninstall] applying full purge (attempt %d)", journal.attempts);

    // 1. Restore Homebrew Menu
    const bool hbOk = restorePlayerHbmenu(root);
    if (stats) stats->hbmenuRestored = hbOk;

    // 2. Ownership-aware inventory removal of all non-daemon components
    std::string failedPath;
    bool allRemoved = true;

    const std::string nonDaemonPaths[] = {
        joinRoot(root, kRelNotifierDirectory),
        joinRoot(root, kRelMenuDirectory),
        joinRoot(root, kRelMenuNro),
        joinRoot(root, kRelLoaderDirectory),
        joinRoot(root, kRelLoaderStandaloneNro),
        joinRoot(root, kRelManagerDirectory),
        joinRoot(root, kRelManagerNro),
        joinRoot(root, kRelUltrahandPackageDirectory),
        joinRoot(root, kRelManagerBootLog),
        joinRoot(root, kRelLegacyMenuDirectory),
        joinRoot(root, kRelLegacyMenuNro),
        joinRoot(root, kRelLegacyLoaderDirectory),
        joinRoot(root, kRelLegacyLoaderNro),
        joinRoot(root, kRelLegacyManagerDirectory),
        joinRoot(root, kRelLegacyManagerNro),
        joinRoot(root, kRelLegacyUltrahandPackageDirectory),
        joinRoot(root, kRelLegacyBackupDirectory),
        joinRoot(root, kRelLegacyConfigDirectory),
        joinRoot(root, kRelBackupDirectory),
    };

    std::atomic<uint64_t> count{0};
    for (const auto& p : nonDaemonPaths) {
        std::string itemFailed;
        if (!switchu::removeRecursive(p, &itemFailed, &count)) {
            allRemoved = false;
            switchu::FileLog::log("[uninstall] failed to remove path: %s", itemFailed.c_str());
            if (stats && stats->firstFailedPath.empty()) stats->firstFailedPath = itemFailed;
            if (failedPath.empty()) failedPath = itemFailed;
        }
    }

    // 3. Purge config directory (configs, themes, artwork, cache, logs, update)
    switchu::FileLog::close();

    const std::string configDir = joinRoot(root, kRelConfigDirectory);
    std::string configFailed;
    if (!switchu::removeRecursive(configDir, &configFailed, &count)) {
        allRemoved = false;
        if (stats && stats->firstFailedPath.empty()) stats->firstFailedPath = configFailed;
        if (failedPath.empty()) failedPath = configFailed;
        #if defined(__SWITCH__)
        svcOutputDebugString("[OmniLaunch-daemon] config purge incomplete", 43);
        #endif
    }

    if (stats) stats->removedItems = static_cast<uint32_t>(count.load());

    // 4. Post-removal verification
    bool residualsExist = false;
    struct stat verifySt {};
    if (stat(configDir.c_str(), &verifySt) == 0) residualsExist = true;
    for (const auto& p : nonDaemonPaths) {
        if (stat(p.c_str(), &verifySt) == 0) {
            residualsExist = true;
            break;
        }
    }

    if (allRemoved && !residualsExist) {
        // Complete cleanup succeeded! Remove cleanup authority (daemon override) last.
        const bool authorityDisabled = disableOrRemoveAuthority(overrideDir);
        switchu::commitSdCard("self-uninstall complete");

        #if defined(__SWITCH__)
        svcOutputDebugString("[OmniLaunch-daemon] full purge applied; stock qlaunch starts now", 61);
        #endif
        return authorityDisabled ? StagedRequestResult::Applied : StagedRequestResult::AppliedWithResiduals;
    }

    // Residuals exist:
    if (journal.attempts < kMaxAttempts) {
        // Retain cleanup authority for retry on next boot
        switchu::commitSdCard("self-uninstall partial progress");
        return StagedRequestResult::Pending;
    } else {
        // Reached maximum attempts: write residual report on root, disable cleanup authority, reboot to stock
        std::ofstream resOut(residualFile, std::ios::app);
        if (resOut.is_open()) {
            resOut << "OmniLaunch self-uninstall incomplete after max attempts.\nFirst failed path: " << failedPath << "\n";
            resOut.close();
        }
        disableOrRemoveAuthority(overrideDir);
        switchu::commitSdCard("self-uninstall residual commit");

        if (stats) stats->failedItems++;
        return StagedRequestResult::AppliedWithResiduals;
    }
}

} // namespace switchu::daemon::self_uninstall
