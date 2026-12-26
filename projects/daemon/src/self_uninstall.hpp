#pragma once
#include <cstdint>
#include <string>

namespace switchu::daemon::self_uninstall {

#if !defined(__SWITCH__) || defined(SWITCHU_TEST)
// Fault injection for the host lifecycle suite. Only compiled outside the
// console build (or under SWITCHU_TEST), so production has no test path.
inline bool (*g_journalWriteFaultHook)() = nullptr;
// Makes the neutralisation renames (request, journal) fail.
inline bool (*g_renameFaultHook)(const std::string& from, const std::string& to) = nullptr;
// Makes the residual-report write fail.
inline bool (*g_residualWriteFaultHook)(const std::string& path) = nullptr;
// Makes a single removal fail, so the "cannot delete" paths are exercised with
// the real production logic rather than by asserting on a comment.
inline bool (*g_removeFaultHook)(const std::string& path) = nullptr;
// Makes the card commit fail (the fsdev flush), independently of the writes.
inline bool (*g_commitFaultHook)(const char* reason) = nullptr;

#endif

enum class StagedRequestResult {
    None,
    Pending,
    Applied,
    AppliedWithResiduals,
    // The request or journal is not authority for this installation: it was
    // moved aside and nothing was destroyed. The caller keeps booting.
    Stale,
    // The journal belonged to an earlier transaction that this installation has
    // replaced: a path it deleted and recorded came back, or the installation
    // was written again since it started. The journal and any leftover request
    // are neutralised, a diagnostic is written, nothing is destroyed and no
    // power request follows. This installation is not being removed, so a staged
    // update still applies; a renewed confirmation is a new transaction.
    Superseded,
    // Progress cannot be persisted or made (journal, request removal, commit or
    // authority removal failed). Cleanup authority is kept and the caller must
    // NOT reboot into the same unresolved operation.
    Blocked,
    // Bounded attempts were exhausted. Authority is kept, the residual report is
    // best effort, and the caller keeps booting instead of retrying forever.
    Abandoned,
};

// Whether the daemon may reboot after this outcome. Only a terminal removal or a
// retry that can make progress justifies a reboot; a blocked, stale, superseded
// or abandoned request never does, or the console loops on the same state.
inline bool shouldRebootAfter(StagedRequestResult result) {
    return result == StagedRequestResult::Applied ||
           result == StagedRequestResult::AppliedWithResiduals ||
           result == StagedRequestResult::Pending;
}

// Whether this outcome must keep a staged launcher update from being applied.
// Only an outcome that still holds cleanup authority over THIS installation does:
// the staged payload would restore the override the player asked to remove. A
// stale or superseded transaction has no authority over the installation on the
// card, so it must not block anything the player staged afterwards.
inline bool blocksStagedUpdate(StagedRequestResult result) {
    return result == StagedRequestResult::Blocked ||
           result == StagedRequestResult::Abandoned ||
           result == StagedRequestResult::Stale;
}

inline const char* resultName(StagedRequestResult result) {
    switch (result) {
    case StagedRequestResult::None: return "none";
    case StagedRequestResult::Pending: return "pending";
    case StagedRequestResult::Applied: return "applied";
    case StagedRequestResult::AppliedWithResiduals: return "applied-with-residuals";
    case StagedRequestResult::Stale: return "stale";
    case StagedRequestResult::Superseded: return "superseded";
    case StagedRequestResult::Blocked: return "blocked";
    case StagedRequestResult::Abandoned: return "abandoned";
    }
    return "unknown";
}

struct ExecutionStats {
    bool hbmenuRestored = false;
    bool authorityRemoved = false;
    bool residualReportWritten = false;
    bool journalPersistenceFailed = false;
    uint32_t removedItems = 0;
    uint32_t failedItems = 0;
    std::string firstFailedPath;
    std::string phase;
};

// Applies a staged self-uninstall request or resumes an interrupted one.
//
// `root` defaults to "sdmc:" and exists so the host suites can drive the real
// logic against a fixture tree. The daemon calls it once at boot, before the
// menu starts and before any staged update is applied.
StagedRequestResult applyStagedRequest(const std::string& root = "sdmc:",
                                      ExecutionStats* stats = nullptr);

} // namespace switchu::daemon::self_uninstall
