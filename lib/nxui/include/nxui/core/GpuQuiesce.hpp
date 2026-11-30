#pragma once
// Decisions about when GPU-visible memory may be released. Free of deko3d and
// libnx so the exact production predicates run in host tests.
//
// Evidence (devkitPro/deko3d v0.5.0 source/dk_queue.cpp, gpu_error.cpp,
// dk_fence.cpp; the packaged library is 0.5.0-1, byte identity with that tag is
// not established):
//  * A timed fence wait returning Timeout says nothing about completion.
//  * When a queue enters its error state the library forces the queue semaphore
//    to its latest value to release waiters, so a SUCCESSFUL fence wait proves
//    completion only if the queue is still healthy once the wait returned.
//  * Queue::waitIdle() returns void, returns at once on an error-state queue
//    and discards a failed fence wait, so it proves nothing by itself.
//  * ~Queue() skips its wait on an error-state queue and closes the GPU channel.
//    This code does not rely on what Horizon does to in-flight work after that
//    or after process exit: when completion is unproven nothing is destroyed.
//  * GpuDevice's local stop flag is set for confirmed failure AND for timeouts.
//    It means "stop issuing work", never "quiescent", and is not an input here.
#include <atomic>

namespace nxui {

enum class FenceOutcome { Success, Timeout, Failed };

// Completion is proven only by a successful wait with the queue still healthy.
inline bool completionProven(FenceOutcome outcome, bool libraryErrorStateAfter) {
    return outcome == FenceOutcome::Success && !libraryErrorStateAfter;
}

// Whole quiesce decision. With no queue nothing can still reference memory.
// A queue already in the library's error state is never proven. Otherwise the
// real fence wait decides.
inline bool quiesceProven(bool queueExists, bool libraryErrorBefore,
                          FenceOutcome outcome, bool libraryErrorAfter) {
    if (!queueExists) return true;
    if (libraryErrorBefore) return false;
    return completionProven(outcome, libraryErrorAfter);
}

// Process-wide, sticky: set when a quiesce could not prove completion. From
// then on every owner of GPU memory leaks it instead of destroying it.
inline std::atomic<bool>& gpuMemoryPinnedFlag() {
    static std::atomic<bool> flag{false};
    return flag;
}
inline bool gpuMemoryPinned() { return gpuMemoryPinnedFlag().load(std::memory_order_acquire); }
inline void pinGpuMemory()    { gpuMemoryPinnedFlag().store(true, std::memory_order_release); }

} // namespace nxui
