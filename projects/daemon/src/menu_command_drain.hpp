#pragma once

namespace switchu::daemon::menu_la {

// Outcome of one pop attempt on a finished holder's interactive output queue.
enum class PopStatus { Item, Empty, Failed };

// Outcome of one bounded drain slice.
enum class DrainStatus {
    Drained, // the queue is provably empty: the holder may be closed
    Budget,  // slice budget used up with more possibly pending: keep the holder
    Failed,  // unexpected pop error: keep the holder, retry within a bound
};

// Classify a pop that returned a failure Result.
//
// libnx (v4.12.0 applet.c / applet.h) returns the raw service Result for
// appletHolderPopInteractiveOutData and documents the output event as signalled
// while a storage is queued and cleared by the system when the last one is
// popped. The Result code for "queue empty" is NOT established from a primary
// source or from hardware, so it is never compared. Instead:
//   event observed and NOT signalled (wait timed out)  -> Empty   (nothing queued)
//   event observed and signalled                       -> Failed  (data still queued)
//   event unavailable or unexpected wait result        -> Failed  (cannot tell)
// This is a conservative reading of the documented event contract; hardware
// logs of the terminal pop code remain a pending acceptance gate.
inline PopStatus classifyFailedPop(bool eventObserved, bool eventSignaled) {
    if (eventObserved && !eventSignaled)
        return PopStatus::Empty;
    return PopStatus::Failed;
}

// Drain a finite, already-finished holder queue in bounded slices.
// `pop(process)` pops one item and passes it to `process`, returning a
// PopStatus. FIFO order is preserved, an item is processed exactly once, and a
// failed or empty pop never calls `process`.
template <typename Pop, typename Process>
DrainStatus drainFinishedCommands(Pop&& pop, Process&& process, int budget) {
    for (int i = 0; i < budget; ++i) {
        switch (pop(process)) {
            case PopStatus::Item: break;
            case PopStatus::Empty: return DrainStatus::Drained;
            case PopStatus::Failed: return DrainStatus::Failed;
        }
    }
    return DrainStatus::Budget;
}

// Bounded recovery from unexpected pop failures. The holder is kept (so queued
// commands are not discarded and no new launch/resume can run) for up to
// `kMaxConsecutiveFailures` consecutive failed slices; after that the holder is
// released so the daemon cannot be wedged forever. Giving up never terminates or
// reboots a suspended game; it only closes the daemon's own holder.
// The bound is a duration, not a pass count: the main loop runs a pass every few
// milliseconds, so a count would give a transient service error almost no time.
struct DrainRetryPolicy {
    static constexpr int kMaxConsecutiveFailures = 5;           // and at least:
    static constexpr unsigned long long kMinRetryNs = 2'000'000'000ULL; // 2 s
    int consecutiveFailures = 0;
    unsigned long long firstFailureNs = 0;

    void reset() { consecutiveFailures = 0; firstFailureNs = 0; }
    // Record one failed slice at monotonic time `nowNs`. Returns true when both
    // the pass count and the elapsed time bounds are exhausted.
    bool onFailure(unsigned long long nowNs) {
        if (consecutiveFailures == 0)
            firstFailureNs = nowNs;
        ++consecutiveFailures;
        return consecutiveFailures >= kMaxConsecutiveFailures &&
               nowNs - firstFailureNs >= kMinRetryNs;
    }
    // A processed item or a clean drain ends the failure streak.
    void onProgress() { reset(); }
};

} // namespace switchu::daemon::menu_la
