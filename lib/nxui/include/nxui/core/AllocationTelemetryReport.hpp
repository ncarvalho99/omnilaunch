#pragma once

// Production glue between GpuDevice's allocation sites and the allocation-free
// Policy in AllocationTelemetry.hpp: fixed-size record builders, the integer-only
// line formatter, and a bounded, noexcept drain. Header-only and free of any
// libnx/deko3d dependency so the REAL code that GpuDevice.cpp runs is compiled
// and tested on the host.
//
// Threading contract
//  * Producers (recordAttempt/recordFailure) may run on any thread: one
//    try-lock attempt, no spin, no heap, no throw. A lost lock is counted as
//    contention and the record is dropped. Callers never wait and never change
//    their allocation decision on the result.
//  * drainTo() is the single consumer. It is meant for the render thread, but a
//    concurrent or re-entrant call is harmless: it returns immediately.
//
// Sink contract (why drainTo has try/catch)
//  The production sink is DebugLog::log -> FileLog::log, which builds a
//  std::string and takes std::mutex locks: it CAN throw std::bad_alloc (and, in
//  principle, std::system_error). drainTo is noexcept, so an escaping exception
//  would be std::terminate. Every sink call is therefore wrapped in
//  try { } catch (...) { } when exceptions are enabled (all targets build with
//  -fexceptions). With -fno-exceptions the wrapper compiles out and the sink must
//  not fail; that configuration is unsupported by the current build.
//  A sink exception is counted (DrainState::sinkFaults), ends the drain, and the
//  popped record is lost (reported through the counter line, never retried).
//
// Durability: a successful sink call is NOT proof the line reached the SD card
// (FileLog may buffer until flushIfStale / the background writer). The
// synchronous pre-create GpuDevice traceAlloc line remains the only fatal-path
// evidence for allocations >= 1 MiB; this channel reports failures that RETURN.
#include <nxui/core/AllocationTelemetry.hpp>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace nxui::allocation_telemetry {

using Sink = void (*)(const char*);

inline constexpr std::size_t kGpuAttemptSlots = 8;
inline constexpr std::size_t kGpuFailureSlots = 16;
// Attempts: first 8, then every 64th. Failures: first 16, then every 8th; the
// totals and the sampled-out count stay exact in the counter line either way.
inline constexpr Rate kGpuAttemptRate{8, 64};
inline constexpr Rate kGpuFailureRate{16, 8};
using GpuPolicy = Policy<kGpuAttemptSlots, kGpuFailureSlots>;

inline constexpr std::size_t kMaxEventsPerDrain = 4;
inline constexpr std::uint32_t kCounterPeriodDrains = 300;  // ~5 s at 60 fps
inline constexpr std::size_t kLineBytes = 256;

inline const char* categoryName(Category c) noexcept {
    switch (c) {
        case Category::Image: return "image";
        case Category::PoolChunk: return "pool-chunk";
        case Category::UploadStaging: return "upload-staging";
        case Category::Other: return "other";
        case Category::PoolImage: return "pool-image";
        case Category::ArenaImage: return "arena-image";
        case Category::ArenaChunk: return "arena-chunk";
        case Category::FrameDump: return "frame-dump";
        case Category::Offscreen: return "offscreen";
    }
    return "?";
}

inline const char* causeName(Cause c) noexcept {
    switch (c) {
        case Cause::None: return "none";
        case Cause::BudgetRefused: return "budget-refused";
        case Cause::BackingUnavailable: return "backing-unavailable";
        case Cause::DriverFailure: return "driver-null";
        case Cause::Other: return "other";
        case Cause::PoolExhausted: return "pool-exhausted";
        case Cause::QueueFault: return "queue-fault";
    }
    return "?";
}

inline Record makeAttempt(Category cat, std::uint64_t requested, std::uint64_t imageUsed,
                          std::uint64_t imageBudget, std::uint32_t alignment,
                          std::uint32_t frame) noexcept {
    return Record{Kind::Attempt, cat, Cause::None, requested, imageUsed, imageBudget,
                  alignment, frame};
}

inline Record makeFailure(Category cat, Cause cause, std::uint64_t requested,
                          std::uint64_t imageUsed, std::uint64_t imageBudget,
                          std::uint32_t alignment, std::uint32_t frame) noexcept {
    return Record{Kind::Failure, cat, cause, requested, imageUsed, imageBudget, alignment, frame};
}

// Integer-only on purpose (no floating-point formatting on the pressure path).
// Always NUL-terminates when cap > 0; returns the stored length (truncated).
inline std::size_t formatRecord(char* buf, std::size_t cap, const Record& r) noexcept {
    if (!buf || cap == 0) return 0;
    int n;
    if (r.kind == Kind::Failure) {
        n = std::snprintf(buf, cap,
                          "[alloc-fail] cause=%s cat=%s size=%llu align=%u image=%llu/%llu frame=%u",
                          causeName(r.cause), categoryName(r.category),
                          (unsigned long long)r.requested, (unsigned)r.alignment,
                          (unsigned long long)r.imageUsed, (unsigned long long)r.imageBudget,
                          (unsigned)r.frame);
    } else {
        n = std::snprintf(buf, cap,
                          "[alloc-attempt] cat=%s size=%llu align=%u image=%llu/%llu frame=%u",
                          categoryName(r.category), (unsigned long long)r.requested,
                          (unsigned)r.alignment, (unsigned long long)r.imageUsed,
                          (unsigned long long)r.imageBudget, (unsigned)r.frame);
    }
    if (n < 0) { buf[0] = '\0'; return 0; }
    return (std::size_t)n < cap ? (std::size_t)n : cap - 1;
}

// Counters that must not change silently; compared to suppress an unchanged line.
struct Fingerprint {
    std::uint64_t v[10]{};
    bool operator==(const Fingerprint& o) const noexcept {
        for (int i = 0; i < 10; ++i) if (v[i] != o.v[i]) return false;
        return true;
    }
};

struct DrainState {
    std::atomic_flag busy = ATOMIC_FLAG_INIT;  // single drainer at a time
    std::uint32_t sinceCounter = 0;            // drains since the last counter line
    std::uint32_t sinkFaults = 0;              // sink exceptions swallowed (mod 2^32)
    std::uint64_t linesEmitted = 0;
    Fingerprint last{};
};

struct DrainResult {
    std::size_t events = 0;
    bool counterEmitted = false;
    bool sinkFaulted = false;
    bool contended = false;
    bool reentered = false;
};

inline Fingerprint fingerprint(const Snapshot& s, std::uint32_t sinkFaults) noexcept {
    Fingerprint f;
    f.v[0] = s.counts.attempts;        f.v[1] = s.counts.failures;
    f.v[2] = s.counts.attemptSampledOut; f.v[3] = s.counts.failureSampledOut;
    f.v[4] = s.counts.attemptOverflow; f.v[5] = s.counts.failureOverflow;
    f.v[6] = s.attemptContention;      f.v[7] = s.failureContention;
    f.v[8] = s.consumerContention;     f.v[9] = sinkFaults;
    return f;
}

inline std::size_t formatCounters(char* buf, std::size_t cap, const Snapshot& s,
                                  std::uint32_t sinkFaults) noexcept {
    if (!buf || cap == 0) return 0;
    const int n = std::snprintf(
        buf, cap,
        "[alloc-stats] attempts=%llu failures=%llu sampledOut=%llu/%llu overflow=%llu/%llu "
        "contention=%u/%u/%u sinkFaults=%u pending=%llu/%llu",
        (unsigned long long)s.counts.attempts, (unsigned long long)s.counts.failures,
        (unsigned long long)s.counts.attemptSampledOut,
        (unsigned long long)s.counts.failureSampledOut,
        (unsigned long long)s.counts.attemptOverflow,
        (unsigned long long)s.counts.failureOverflow, (unsigned)s.attemptContention,
        (unsigned)s.failureContention, (unsigned)s.consumerContention, (unsigned)sinkFaults,
        (unsigned long long)s.attemptsPending, (unsigned long long)s.failuresPending);
    if (n < 0) { buf[0] = '\0'; return 0; }
    return (std::size_t)n < cap ? (std::size_t)n : cap - 1;
}

namespace detail {
// false => the sink threw (or would have); the caller stops draining.
inline bool deliver(Sink sink, const char* line, DrainState& st) noexcept {
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
    try {
        sink(line);
    } catch (...) {
        ++st.sinkFaults;
        return false;
    }
#else
    sink(line);
#endif
    ++st.linesEmitted;
    return true;
}
} // namespace detail

// Producer helpers: every call is one try-lock, nothing else.
template <class P>
inline Result recordAttempt(P& p, Category cat, std::uint64_t requested, std::uint64_t used,
                            std::uint64_t budget, std::uint32_t align, std::uint32_t frame) noexcept {
    return p.record(makeAttempt(cat, requested, used, budget, align, frame));
}
template <class P>
inline Result recordFailure(P& p, Category cat, Cause cause, std::uint64_t requested,
                            std::uint64_t used, std::uint64_t budget, std::uint32_t align,
                            std::uint32_t frame) noexcept {
    return p.record(makeFailure(cat, cause, requested, used, budget, align, frame));
}

// Emits at most maxEvents lines (failures first; the periodic counter line is
// one of them). Formats into a fixed stack buffer; never allocates, never
// throws, holds no policy lock while calling the sink. A null sink leaves the
// queues untouched (nothing is popped and lost).
template <class P>
inline DrainResult drainTo(P& policy, Sink sink, DrainState& st,
                           std::size_t maxEvents = kMaxEventsPerDrain) noexcept {
    DrainResult res;
    if (!sink || maxEvents == 0) return res;
    if (st.busy.test_and_set(std::memory_order_acquire)) { res.reentered = true; return res; }
    struct Release {
        DrainState& s;
        ~Release() noexcept { s.busy.clear(std::memory_order_release); }
    } release{st};

    if (st.sinceCounter != UINT32_MAX) ++st.sinceCounter;
    bool counterDue = false;
    if (st.sinceCounter >= kCounterPeriodDrains) {
        Snapshot probe{};
        if (!policy.snapshot(probe)) res.contended = true;
        else if (!(fingerprint(probe, st.sinkFaults) == st.last)) counterDue = true;
        else st.sinceCounter = 0;  // nothing changed: stay silent for another period
    }

    char buf[kLineBytes];
    const std::size_t eventBudget = (counterDue && maxEvents > 1) ? maxEvents - 1 : maxEvents;
    while (res.events < eventBudget) {
        Record rec{};
        const PopResult pr = policy.pop(rec);
        if (pr == PopResult::Contended) { res.contended = true; break; }
        if (pr == PopResult::Empty) break;
        formatRecord(buf, sizeof buf, rec);
        if (!detail::deliver(sink, buf, st)) { res.sinkFaulted = true; break; }
        ++res.events;
    }

    if (counterDue && !res.sinkFaulted && res.events < maxEvents) {
        Snapshot snap{};
        if (policy.snapshot(snap)) {
            formatCounters(buf, sizeof buf, snap, st.sinkFaults);
            if (detail::deliver(sink, buf, st)) {
                ++res.events;
                res.counterEmitted = true;
                st.last = fingerprint(snap, st.sinkFaults);
                st.sinceCounter = 0;
            } else {
                res.sinkFaulted = true;
            }
        } else {
            res.contended = true;
        }
    }
    return res;
}

} // namespace nxui::allocation_telemetry
