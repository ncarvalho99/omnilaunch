#pragma once

#include <cstdint>
#include <string>

namespace switchu::daemon::config_backup {

enum class ConfigStatus {
    Valid,
    Missing,
    Empty,
    Malformed,
    Unreadable
};

enum class PreflightStatus {
    NormalValid,           // Normal boot fast path: config.json is present and valid
    CleanInstall,          // First installation: no config, no backup
    RestoredSuccessfully,  // Missing/malformed config was successfully restored from backup
    RestorationFailed      // Config missing/malformed and restore failed or no valid backup
};

enum class BackupState {
    Idle,
    Scheduled,
    Running,
    Success,
    Failed,
    Cancelled
};

struct PreflightResult {
    PreflightStatus status = PreflightStatus::CleanInstall;
    ConfigStatus configStatus = ConfigStatus::Missing;
    bool hadConfig = false;        // Backwards compatibility: true if configStatus == Valid
    bool restored = false;         // Backwards compatibility: true if status == RestoredSuccessfully
    bool restorationFailed = false;
    unsigned copied = 0;
    unsigned unchanged = 0;
    unsigned failed = 0;
    unsigned long long bytes = 0;
    unsigned long long elapsedUs = 0;
};

// Configuration validation (lightweight, bounded, no external dependencies).
ConfigStatus validateConfigFile(const std::string& path);
const char* configStatusToString(ConfigStatus status);

// Fast synchronous preflight executed before menu launch at boot.
// - If config.json exists and is valid JSON object, returns immediately (< 1ms fast path).
// - If missing/empty/malformed, locates verified backup and restores synchronously.
// - Preserves malformed original files as diagnostic evidence (.malformed).
PreflightResult preflightAndRestoreIfNeeded();

// Schedule routine incremental backup in a bounded low-priority background worker.
// Called after menu health is confirmed in Normal boot stage.
void scheduleDeferredBackup();

// Register predicate (e.g. shouldDeferViewPolling) to pause backup worker during games.
using PausePredicate = bool (*)();
void setPausePredicate(PausePredicate predicate);

// Thread-safe pause state published by daemon main loop.
void setGameForegroundPaused(bool paused);

// Pause or resume the deferred backup worker.
void pauseDeferredBackup();
void resumeDeferredBackup();

// Cancel and cleanly join any running deferred backup worker.
void stopDeferredBackup();

// State queries
BackupState getBackupState();
bool isBackupCompleted();
unsigned getBackupRetryCount();
void setBackupRetryCountForTesting(unsigned count);

// Interrupted replacement recovery helpers
bool resolveInterruptedFile(const std::string& targetPath);
void recoverInterruptedDirectory(const std::string& dirPath);

// Legacy entry point preserved for backward compatibility and tests.
void restoreOrBackUp();

// Test support helpers to configure custom directory roots and run routine backup synchronously.
void setCustomRootsForTesting(const char* configRoot, const char* backupRoot, const char* legacyRoot);
void resetRootsForTesting();
bool executeRoutineBackup(bool* wasCancelled = nullptr);

namespace test_hooks {
struct Faults {
    const char* targetFilter = nullptr;
    bool failStagingRename = false;
    bool failFinalRename = false;
    bool failRollbackRename = false;
    bool interruptAfterStaging = false;
    bool failSdCommit = false;
    bool modifySourceDuringCopy = false;
    void (*onChunkCopied)(size_t bytesWritten) = nullptr;
    void (*onChunkCompared)(size_t bytesRead) = nullptr;
};
void setFaults(const Faults& faults);
void resetFaults();
} // namespace test_hooks

} // namespace switchu::daemon::config_backup
