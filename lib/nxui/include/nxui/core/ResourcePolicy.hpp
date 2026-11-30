#pragma once
// Pure policy and formatting helpers for allocation failures and memory
// telemetry (Allocation Telemetry). No heap allocation, no locks beyond a spin flag, no
// platform calls, and NO floating-point formatting: newlib's float printf goes
// through _dtoa_r/Balloc and can itself allocate, which a failure path must not
// do. Everything is integer KiB. Exercised by host tests as the same code the
// menu runs.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace nxui {

// Why a texture load did not produce a texture. Callers use it to decide between
// "try again later" and "this image is bad".
enum class LoadStatus : std::uint8_t {
    Ok = 0,
    AllocUnavailable,   // the nonfatal backing allocation was refused (heap)
    BudgetRefused,      // the logical image budget would be exceeded
    QueueError,         // the GPU queue is in an error state
    Pinned,             // GPU completion unproven; nothing may be loaded
    DecodeFailed,       // the compressed image could not be decoded
    Refused,            // size/dimensions rejected
    UploadFailed,       // the GPU upload could not be recorded
    NoDescriptor,       // descriptor pool full
};

// Failures that may clear when memory is released: retry later, keep the data.
inline bool isResourcePressure(LoadStatus s) noexcept {
    return s == LoadStatus::AllocUnavailable || s == LoadStatus::BudgetRefused;
}

inline const char* loadStatusName(LoadStatus s) noexcept {
    switch (s) {
    case LoadStatus::Ok: return "ok";
    case LoadStatus::AllocUnavailable: return "alloc-unavailable";
    case LoadStatus::BudgetRefused: return "budget-refused";
    case LoadStatus::QueueError: return "queue-error";
    case LoadStatus::Pinned: return "pinned";
    case LoadStatus::DecodeFailed: return "decode-failed";
    case LoadStatus::Refused: return "refused";
    case LoadStatus::UploadFailed: return "upload-failed";
    case LoadStatus::NoDescriptor: return "no-descriptor";
    }
    return "?";
}

// Retry gate for an optional resource whose allocation was refused. After a
// refusal the next attempt waits the whole cooldown; each further consecutive
// refusal doubles the wait up to maxCooldownFrames. A success resets it.
//
// There is deliberately NO early-retry path. A failed upload retires its own
// destination block, which looks exactly like "memory was released"; any signal
// derived from releases would reopen the window that same frame and turn one
// refusal into a retry loop (decode of up to 11.8 MB per attempt). Recovery is
// bounded instead: the longest wait is maxCooldownFrames (60 s at 60 fps).
class RetryGate {
public:
    // Both bounds are normalized against each other: the cooldown is never zero
    // frames, whatever the caller passes.
    RetryGate(std::uint32_t baseFrames = 120, std::uint32_t maxFrames = 3600) noexcept
        : m_base(baseFrames ? baseFrames : 1), m_max(maxFrames < m_base ? m_base : maxFrames) {}

    // Elapsed-frame arithmetic, not a deadline sum that could wrap. A frame
    // counter that went backwards (it cannot in the product) reads as "allowed".
    bool allowed(std::uint64_t frame) const noexcept {
        if (m_failures == 0)
            return true;
        return frame < m_failedAt || frame - m_failedAt >= m_cooldown;
    }
    void onFailure(std::uint64_t frame) noexcept {
        if (m_failures == 0) {
            m_cooldown = m_base;
        } else {
            const std::uint64_t doubled = static_cast<std::uint64_t>(m_cooldown) * 2u;
            m_cooldown = doubled > m_max ? m_max : static_cast<std::uint32_t>(doubled);
        }
        if (m_failures < UINT32_MAX) ++m_failures;
        m_failedAt = frame;
    }
    void onSuccess() noexcept { m_failures = 0; m_cooldown = m_base; }
    std::uint32_t failures() const noexcept { return m_failures; }
    std::uint32_t cooldown() const noexcept { return m_failures ? m_cooldown : 0; }
    // First frame at which allowed() is true again (valid only while failures() > 0).
    std::uint64_t readyAt() const noexcept { return m_failedAt + m_cooldown; }

private:
    std::uint32_t m_base;
    std::uint32_t m_max;
    std::uint32_t m_cooldown = 0;
    std::uint32_t m_failures = 0;
    std::uint64_t m_failedAt = 0;
};

// A worker thread could not DECODE a source because the heap refused an
// allocation. The source (compressed bytes, or a file that is still on the card)
// is fine, so the entry must not be written off and nothing may be fetched again.
// The worker only raises the flag (under the owner's mutex; it has no frame
// counter); the render thread arms the gate on its next pass and, once the whole
// cooldown has run, lets the entry restart its decode. All state transitions of
// that protocol live here so the host tests exercise the production code.
class DecodeDeferral {
public:
    // Worker side, under the owner's mutex.
    void defer() noexcept { m_deferred = true; m_armed = false; }
    bool deferred() const noexcept { return m_deferred; }
    // Render-thread side, under the same mutex. Returns true exactly once per
    // deferral, when the decode may be started again.
    bool poll(std::uint64_t frame, RetryGate& gate) noexcept {
        if (!m_deferred)
            return false;
        if (!m_armed) {            // first look: start the cooldown from NOW
            gate.onFailure(frame);
            m_armed = true;
            return false;
        }
        if (!gate.allowed(frame))
            return false;
        m_deferred = false;
        m_armed = false;
        return true;
    }
    void clear() noexcept { m_deferred = false; m_armed = false; }
private:
    bool m_deferred = false;
    bool m_armed = false;
};

// Byte budget for compressed data held in RAM. An entry-count cap alone does not bound memory (a preview
// sheet can be ~12 MB of JPEG, so 64 entries could pin hundreds of MB). admit() accounts a new holding; a
// single item above perItemMax or one that would exceed total is refused, so the caller drops it instead of
// retaining it. Pure arithmetic, overflow-safe.
class ByteBudget {
public:
    ByteBudget(std::size_t total, std::size_t perItemMax) noexcept : m_total(total), m_item(perItemMax) {}
    bool admit(std::size_t bytes) noexcept {
        if (bytes > m_item || bytes > m_total || m_held > m_total - bytes) { ++m_refused; return false; }
        m_held += bytes;
        return true;
    }
    void release(std::size_t bytes) noexcept { m_held = bytes > m_held ? 0 : m_held - bytes; }
    std::size_t held() const noexcept { return m_held; }
    std::size_t refused() const noexcept { return m_refused; }
private:
    std::size_t m_total, m_item, m_held = 0, m_refused = 0;
};

// Emits the first firstN events, then every everyK-th. Bounds log volume when a
// failure repeats.
class EventRateLimiter {
public:
    EventRateLimiter(std::uint32_t firstN = 8, std::uint32_t everyK = 64) noexcept
        : m_first(firstN), m_every(everyK ? everyK : 1) {}
    bool shouldLog() noexcept {
        const std::uint64_t n = m_seen++;
        if (n < m_first) return true;
        return ((n - m_first) % m_every) == m_every - 1;
    }
    std::uint64_t seen() const noexcept { return m_seen; }
private:
    std::uint32_t m_first;
    std::uint32_t m_every;
    std::uint64_t m_seen = 0;
};

// Fixed-size ring of short text events. push() copies into static storage under
// a spin flag and never allocates, so it is safe on a failure path; drain() is
// called later from a normal context that may log. When full the oldest event is
// overwritten and counted as dropped.
template <std::size_t N, std::size_t L>
class EventRing {
public:
    void push(const char* text) noexcept {
        lock();
        char* dst = m_slot[m_head % N];
        std::size_t i = 0;
        if (text) for (; i + 1 < L && text[i]; ++i) dst[i] = text[i];
        dst[i] = 0;
        ++m_head;
        if (m_count < N) ++m_count; else { ++m_dropped; }
        unlock();
    }
    // Copies the oldest event into out (at most n-1 chars) and removes it.
    bool pop(char* out, std::size_t n) noexcept {
        if (!out || n == 0) return false;
        lock();
        if (m_count == 0) { unlock(); out[0] = 0; return false; }
        const std::uint64_t idx = m_head - m_count;
        const char* src = m_slot[idx % N];
        std::size_t i = 0;
        for (; i + 1 < n && src[i]; ++i) out[i] = src[i];
        out[i] = 0;
        --m_count;
        unlock();
        return true;
    }
    std::uint64_t dropped() const noexcept { return m_dropped; }
    std::size_t pending() const noexcept { return m_count; }
private:
    void lock() noexcept { while (m_flag.test_and_set(std::memory_order_acquire)) {} }
    void unlock() noexcept { m_flag.clear(std::memory_order_release); }
    std::atomic_flag m_flag = ATOMIC_FLAG_INIT;
    char m_slot[N][L] = {};
    std::uint64_t m_head = 0;
    std::size_t m_count = 0;
    std::uint64_t m_dropped = 0;
};

// Allocator-native heap facts (newlib mallinfo). largestFree is deliberately
// absent: mallinfo cannot report it and it must not be invented.
struct HeapSample {
    std::uint64_t arena = 0;        // bytes obtained from sbrk
    std::uint64_t inUse = 0;        // uordblks
    std::uint64_t freeBytes = 0;    // fordblks
    std::uint64_t freeChunks = 0;   // ordblks
    std::uint64_t topFree = 0;      // keepcost: releasable top chunk
    std::uint64_t unclaimed = 0;    // heap reservation not yet handed to malloc
    bool valid = false;
};

// Contiguous bytes at the end of the heap: the top free chunk plus the
// reservation malloc has not claimed yet. This is NOT the largest free block
// (interior chunks may be larger) and NOT a guarantee for an aligned request: an
// aligned_alloc(a, n) can need up to n + a + MINSIZE, so n is only assured when
// n + 4096 + 32 <= this value.
inline std::uint64_t contiguousBytesAtTop(const HeapSample& h) noexcept {
    return h.topFree + h.unclaimed;
}
// Not wired into any upload decision currently (telemetry/diagnosis only).
inline bool alignedRequestAssured(const HeapSample& h, std::uint64_t n, std::uint64_t align = 4096) noexcept {
    return h.valid && n + align + 32u <= contiguousBytesAtTop(h);
}

struct GfxSample {
    std::uint64_t imageLogical = 0;
    std::uint64_t imageBudget = 0;
    std::uint64_t imageHighWater = 0;
    std::uint64_t retiredTextures = 0;
    std::uint64_t retiredBytes = 0;
    std::uint64_t backedAllocs = 0;
    std::uint64_t backedFrees = 0;     // backedAllocs - backedFrees is derived, see backedLive()
    std::uint64_t allocAttempts = 0;
    std::uint64_t allocFailures = 0;
    std::uint64_t budgetRefusals = 0;
    std::uint64_t accountingUnderflows = 0;
    std::uint64_t eventsDropped = 0;
    std::uint64_t fontEntries = 0;
    std::uint64_t fontBytes = 0;
    std::uint64_t backedLive() const noexcept { return backedAllocs >= backedFrees ? backedAllocs - backedFrees : 0; }
};

namespace detail {
inline std::size_t finishFormat(char* buf, std::size_t n, int w) noexcept {
    if (w < 0) { buf[0] = 0; return 0; }
    return static_cast<std::size_t>(w) >= n ? n - 1 : static_cast<std::size_t>(w);
}
inline unsigned long long kib(std::uint64_t v) noexcept { return static_cast<unsigned long long>(v >> 10); }
inline unsigned long long u(std::uint64_t v) noexcept { return static_cast<unsigned long long>(v); }
}  // namespace detail

// Integer-only (KiB) telemetry line. Writes at most n bytes including the
// terminator and returns the length written (< n).
inline std::size_t formatMemTelemetry(char* buf, std::size_t n, const HeapSample& h,
                                      const GfxSample& g) noexcept {
    if (!buf || n == 0) return 0;
    using detail::kib; using detail::u;
    int w;
    if (h.valid) {
        w = std::snprintf(buf, n,
            "[mem-telemetry] heap_kb arena=%llu used=%llu free=%llu freechunks=%llu top=%llu unclaimed=%llu "
            "contig_top=%llu largest_free=unavailable | gfx_kb image=%llu/%llu hw=%llu retired=%llu/%llu "
            "backed_live=%llu alloc=%llu fail=%llu budget_refused=%llu acct_underflow=%llu ev_dropped=%llu "
            "| text entries=%llu kb=%llu",
            kib(h.arena), kib(h.inUse), kib(h.freeBytes), u(h.freeChunks), kib(h.topFree), kib(h.unclaimed),
            kib(contiguousBytesAtTop(h)),
            kib(g.imageLogical), kib(g.imageBudget), kib(g.imageHighWater), u(g.retiredTextures), kib(g.retiredBytes),
            u(g.backedLive()), u(g.allocAttempts), u(g.allocFailures), u(g.budgetRefusals),
            u(g.accountingUnderflows), u(g.eventsDropped),
            u(g.fontEntries), kib(g.fontBytes));
    } else {
        w = std::snprintf(buf, n,
            "[mem-telemetry] heap=unavailable | gfx_kb image=%llu/%llu hw=%llu retired=%llu/%llu "
            "backed_live=%llu alloc=%llu fail=%llu budget_refused=%llu",
            kib(g.imageLogical), kib(g.imageBudget), kib(g.imageHighWater), u(g.retiredTextures),
            kib(g.retiredBytes), u(g.backedLive()), u(g.allocAttempts), u(g.allocFailures), u(g.budgetRefusals));
    }
    return detail::finishFormat(buf, n, w);
}

inline std::size_t formatAllocFailure(char* buf, std::size_t n, const char* category,
                                      std::uint64_t requested, std::uint32_t alignment,
                                      const char* cause, std::uint64_t imageUsed,
                                      std::uint64_t imageBudget, std::uint64_t failuresSoFar,
                                      std::uint64_t contigAtTop) noexcept {
    if (!buf || n == 0) return 0;
    using detail::u;
    const int w = std::snprintf(buf, n,
        "[alloc-fail] category=%s requested=%llu align=%u cause=%s image=%llu/%llu failures=%llu contig_top_last=%llu",
        category ? category : "?", u(requested), alignment, cause ? cause : "?",
        u(imageUsed), u(imageBudget), u(failuresSoFar), u(contigAtTop));
    return detail::finishFormat(buf, n, w);
}

}  // namespace nxui
