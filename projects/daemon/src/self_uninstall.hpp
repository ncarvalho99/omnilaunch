#pragma once
#include <cstdint>
#include <string>

namespace switchu::daemon::self_uninstall {

#if !defined(__SWITCH__) || defined(SWITCHU_TEST)
inline bool (*g_journalWriteFaultHook)() = nullptr;
#endif

enum class StagedRequestResult {
    None,
    Pending,
    Applied,
    AppliedWithResiduals,
};

struct ExecutionStats {
    bool hbmenuRestored = false;
    uint32_t removedItems = 0;
    uint32_t failedItems = 0;
    std::string firstFailedPath;
};

// Disables the exact qlaunch ExeFS override when the menu has staged a removal
// request. Runs at boot before the external menu payload is opened. A pending
// request blocks staged updates so they cannot restore an override the player
// asked to disable.
// Takes optional root (defaults to "sdmc:") and stats for regression testing.
StagedRequestResult applyStagedRequest(const std::string& root = "sdmc:",
                                      ExecutionStats* stats = nullptr);

} // namespace switchu::daemon::self_uninstall
