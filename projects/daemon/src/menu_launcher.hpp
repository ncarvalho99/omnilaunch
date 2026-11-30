#pragma once
#include <switchu/smi_protocol.hpp>
#include <switchu/smi_helpers.hpp>
#include <switchu/file_log.hpp>
#include "ecs.hpp"
#include "mem_probe.hpp"
#include "menu_command_drain.hpp"
#include <switch.h>
#include <cstdio>
#include <cstring>

namespace switchu::daemon::menu_la {

static constexpr AppletId kMenuAppletId = AppletId_LibraryAppletPhotoViewer;
static constexpr bool kEnableExternalContentLaunch = true;
static AppletHolder g_holder = {};
static bool g_active = false;
static bool g_holderCreated = false;
static bool g_externalRegistered = false;
static LibAppletExitReason g_lastExitReason = LibAppletExitReason_Normal;
static uint64_t g_lastFinishedTick = 0;
// Incremented every time a menu process is started, so the boot guard can tell
// one run from the next without hooking each of the launch call sites.
static uint32_t g_startSerial = 0;
// Set by checkFinished() when a MenuClosing message was still queued from the
// menu when it exited. handleMenuCommand() pops one message per main-loop tick,
// and MenuClosing is sent at the very end of the menu's teardown, so it can be
// unread by the time the holder reports finished and is closed.
static bool g_closingSeenAtExit = false;
static bool g_finishedJoined = false;
// Consecutive finished-holder drain slices that ended in an unexpected pop
// error. Bounded by DrainRetryPolicy; reset whenever the holder is closed.
static DrainRetryPolicy g_drainRetry{};

struct MenuLaunchTrace {
    uint64_t originTick = 0;
    smi::MenuTransitionReason reason = smi::MenuTransitionReason::Unknown;
    uint64_t prepareStartTick = 0;
    uint64_t registrationStartTick = 0;
    uint64_t registrationEndTick = 0;
    uint64_t createStartTick = 0;
    uint64_t createEndTick = 0;
    uint64_t holderStartCallTick = 0;
    uint64_t holderStartEndTick = 0;
    uint64_t menuReadyReceiveTick = 0;
    // A live frontend switch re-sends MenuReady/MenuFirstFrame inside the same
    // menu process. Those are timed from the switch, not from this launch.
    uint64_t firstFrameTick = 0;
    uint64_t switchCreateStartTick = 0;
};

static MenuLaunchTrace g_launchTrace{};

inline const MenuLaunchTrace& launchTrace() { return g_launchTrace; }
inline uint64_t lastFinishedTick() { return g_lastFinishedTick; }
inline uint32_t startSerial() { return g_startSerial; }
inline bool closingSeenAtExit() { return g_closingSeenAtExit; }
inline void setClosingSeenAtExit(bool seen) { g_closingSeenAtExit = seen; }
inline void markMenuReady(uint64_t tick) { g_launchTrace.menuReadyReceiveTick = tick; }
inline void markFirstFrame(uint64_t tick) { g_launchTrace.firstFrameTick = tick; }
inline void markSwitchCreateStart(uint64_t tick) { g_launchTrace.switchCreateStartTick = tick; }

inline bool hasHolder() {
    return g_holderCreated;
}

inline bool isActive() {
    return g_active && appletHolderActive(&g_holder);
}

inline Result create() {
    g_launchTrace.createStartTick = armGetSystemTick();
    switchu::FileLog::log("[menu_la] create begin active=%d holderActive=%d",
                          g_active ? 1 : 0,
                          (g_active && appletHolderActive(&g_holder)) ? 1 : 0);
    switchu::daemon::mem::snapshot("before-create-menu");
    Result rc = appletCreateLibraryApplet(&g_holder,
        kMenuAppletId, LibAppletMode_AllForeground);
    if (R_FAILED(rc)) {
        g_launchTrace.createEndTick = armGetSystemTick();
        switchu::FileLog::log("[menu_la] CreateLibApplet id=0x%X FAIL: 0x%X",
                              (u32)kMenuAppletId, rc);
        return rc;
    }
    g_launchTrace.createEndTick = armGetSystemTick();
    switchu::FileLog::log("[menu_la] create ok id=0x%X", (u32)kMenuAppletId);
    g_holderCreated = true;
    return 0;
}

inline void cleanupHolder() {
    if (g_holderCreated) {
        appletHolderClose(&g_holder);
        g_holderCreated = false;
    }
    g_active = false;
    g_finishedJoined = false;
    g_drainRetry.reset();
    if (g_externalRegistered) {
        switchu::daemon::unregisterExternalContent(switchu::smi::kMenuTakeoverProgramId);
        g_externalRegistered = false;
    }
}

inline void terminate(u64 timeoutNs = 15'000'000'000ULL);

inline Result prepare() {
    if (g_holderCreated) {
        switchu::FileLog::log("[menu_la] prepare requested while holder exists; terminating first");
        terminate();
    }
    if (kEnableExternalContentLaunch) {
        g_launchTrace.registrationStartTick = armGetSystemTick();
        Result ecsRc = switchu::daemon::registerExternalContent(
            switchu::smi::kMenuTakeoverProgramId, "/switch/OmniLaunch/bin/menu");
        g_launchTrace.registrationEndTick = armGetSystemTick();
        if (R_FAILED(ecsRc)) {
            switchu::FileLog::log("[menu_la] external content registration failed rc=0x%X", ecsRc);
            return ecsRc;
        }
        g_externalRegistered = true;
    }
    return create();
}

inline Result startPrepared(smi::MenuStartMode mode, const smi::SystemStatus& status) {
    if (!g_holderCreated) {
        Result rc = prepare();
        if (R_FAILED(rc))
            return rc;
    }

    g_lastExitReason = LibAppletExitReason_Normal;
    switchu::FileLog::log("[menu_la] start begin mode=%u status.running=%d status.suspended=0x%016lX",
                          static_cast<u32>(mode),
                          status.app_running ? 1 : 0,
                          status.suspended_app_id);
    LibAppletArgs la_args;
    libappletArgsCreate(&la_args, static_cast<u32>(mode));
    libappletArgsSetPlayStartupSound(&la_args, false);
    Result rc = libappletArgsPush(&la_args, &g_holder);
    if (R_FAILED(rc)) {
        switchu::FileLog::log("[menu_la] ArgsPush FAIL: 0x%X", rc);
        cleanupHolder();
        return rc;
    }

    rc = libappletPushInData(&g_holder, &status, sizeof(status));
    if (R_FAILED(rc)) {
        switchu::FileLog::log("[menu_la] PushStatus FAIL: 0x%X", rc);
    } else {
        switchu::FileLog::log("[menu_la] PushStatus ok size=%zu", sizeof(status));
    }

    switchu::FileLog::log("[menu_la] holder start call");
    g_launchTrace.holderStartCallTick = armGetSystemTick();
    rc = appletHolderStart(&g_holder);
    g_launchTrace.holderStartEndTick = armGetSystemTick();
    if (R_FAILED(rc)) {
        switchu::FileLog::log("[menu_la] Start FAIL: 0x%X", rc);
        cleanupHolder();
        return rc;
    }

    g_active = true;
    g_finishedJoined = false;
    ++g_startSerial;
    switchu::FileLog::log("[menu_la] started (mode=%u holderActive=%d)",
                          static_cast<u32>(mode),
                          appletHolderActive(&g_holder) ? 1 : 0);
    return 0;
}

inline Result launch(smi::MenuStartMode mode, const smi::SystemStatus& status) {
    g_launchTrace = {};
    g_launchTrace.originTick = status.transition_origin_tick;
    g_launchTrace.reason = status.transition_reason;
    g_launchTrace.prepareStartTick = armGetSystemTick();
    Result rc = prepare();
    if (R_FAILED(rc)) return rc;
    return startPrepared(mode, status);
}

inline void terminate(u64 timeoutNs) {
    if (!g_holderCreated) return;
    switchu::FileLog::log("[menu_la] terminate begin holderActive=%d",
                          (g_active && appletHolderActive(&g_holder)) ? 1 : 0);
    if (g_active) {
        Result rc = appletHolderRequestExitOrTerminate(&g_holder, timeoutNs);
        switchu::FileLog::log("[menu_la] terminate request rc=0x%X", rc);
        g_lastExitReason = R_SUCCEEDED(rc) ? appletHolderGetExitReason(&g_holder)
                                           : LibAppletExitReason_Unexpected;
    }
    cleanupHolder();
    switchu::FileLog::log("[menu_la] terminate done reason=%d", (int)g_lastExitReason);
}

template <typename Process>
inline bool checkFinished(Process&& process) {
    if (!g_active) return false;
    if (!g_finishedJoined) {
        if (!appletHolderCheckFinished(&g_holder)) return false;
        g_lastFinishedTick = armGetSystemTick();
        appletHolderJoin(&g_holder);
        g_lastExitReason = appletHolderGetExitReason(&g_holder);
        g_finishedJoined = true;
        g_closingSeenAtExit = false;
        switchu::FileLog::log("[menu_la] holder finished reason=%d", (int)g_lastExitReason);
    }
    // Join makes the out-queue finite while the holder session remains open.
    // Process its interactive output directly in FIFO order before closing it.
    // A failed pop is classified with the output event (see classifyFailedPop):
    // only a provably empty queue lets the holder close. An unexpected failure
    // keeps the holder (so pending commands are neither discarded nor run twice
    // and no launch/resume can start while hasHolder()) and is retried for a
    // bounded number of ticks. This never terminates or reboots a game.
    Result popRc = 0;
    Result eventRc = 0;
    Result waitRc = 0;
    bool eventPresent = false;
    int processed = 0;
    auto pop = [&](auto& handler) {
        AppletStorage st;
        popRc = appletHolderPopInteractiveOutData(&g_holder, &st);
        if (R_SUCCEEDED(popRc)) {
            ++processed;
            handler(st);
            return PopStatus::Item;
        }
        Event* outputEvent = nullptr;
        eventRc = appletHolderGetPopInteractiveOutDataEvent(&g_holder, &outputEvent);
        waitRc = eventRc;
        eventPresent = outputEvent != nullptr;
        if (R_SUCCEEDED(eventRc) && outputEvent)
            waitRc = eventWait(outputEvent, 0);
        const bool observed = R_SUCCEEDED(eventRc) && outputEvent &&
            (R_SUCCEEDED(waitRc) || R_VALUE(waitRc) == KERNELRESULT(TimedOut));
        return classifyFailedPop(observed, R_SUCCEEDED(waitRc));
    };
    constexpr int kMaxCommandsPerTick = 16;
    const DrainStatus status = drainFinishedCommands(pop, process, kMaxCommandsPerTick);
    if (processed > 0)
        g_drainRetry.onProgress();
    if (status == DrainStatus::Budget)
        return false;
    // Record every terminal pop result: the command-specific empty result is
    // not established from a primary source, so no code is labelled "normal".
    switchu::FileLog::log("[menu_la] drain terminal status=%d pop=0x%X event=0x%X wait=0x%X present=%d",
                          static_cast<int>(status), popRc, eventRc, waitRc, eventPresent ? 1 : 0);
    if (status == DrainStatus::Failed) {
        if (!g_drainRetry.onFailure(armTicksToNs(armGetSystemTick()))) {
            switchu::FileLog::log("[menu_la] unexpected output pop failure %d/%d; keeping holder",
                                  g_drainRetry.consecutiveFailures,
                                  DrainRetryPolicy::kMaxConsecutiveFailures);
            return false;
        }
        switchu::FileLog::log("[menu_la] output drain failed %d times over >= 2 s; closing holder, queued commands may be lost",
                              g_drainRetry.consecutiveFailures);
    }
    cleanupHolder();
    g_finishedJoined = false;
    return true;
}
inline LibAppletExitReason exitReason() {
    if (g_active)
        return appletHolderGetExitReason(&g_holder);
    return g_lastExitReason;
}

inline Result pushStorage(AppletStorage* st) {
    Result rc = appletHolderPushInteractiveInData(&g_holder, st);
    if (R_FAILED(rc))
        switchu::FileLog::log("[menu_la] PushInteractiveInData FAIL: 0x%X", rc);
    appletStorageClose(st);
    return rc;
}

inline Result popStorage(AppletStorage* st) {
    return appletHolderPopInteractiveOutData(&g_holder, st);
}

}
