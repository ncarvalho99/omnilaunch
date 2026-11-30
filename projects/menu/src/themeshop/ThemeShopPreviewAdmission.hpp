#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <future>
#include <memory>
#include <mutex>
#include <new>
#include <utility>

namespace themeshop::preview {

// ── Measured Bounds & Limits ───────────────────────────────────────────────
//
// Grounded in production catalog data, shipped Switch assets, and the memory
// incident analysis:
// 1. Memory incident telemetry: deko3d abort 0x767 (OutOfMemory)
//    requesting 3,276,800 bytes (1280x640x4 RGBA). stb_image allocates at
//    source dimensions before downscale. A 1280x720 cover is 3,686,400 bytes RGBA.
// 2. Fullscreen theme preview sheets are 2560x1152 (kPreviewSheetMaxSide = 2560).
//    Server MAX_IMAGE_BYTES is 4 MiB (banner_validation.py / BannerCatalog.hpp).
//    Single theme covers/screenshots in romfs/themes measure ~97-100 KiB (JPEG).
// 3. Romfs icon assets measure up to 291 KiB (widget_battery_switch.png) with
//    an average of 31 KiB. An icon atlas (512x512) is ~1 MiB uncompressed RGBA.
//    An individual icon preview (160x160) is ~102.4 KiB uncompressed RGBA.
// 4. Memory budget: Switch HOME menu process heap headroom is ~15-28 MiB.
//    Total preview ledger is budgeted at 12 MiB total across all concurrent
//    in-flight reservations, retained decoded pixels, and cached compressed bytes.

// Maximum incoming payload for a community theme preview or sheet (matches server MAX_IMAGE_BYTES).
constexpr std::size_t kMaxCommunityPreviewBytes = 4 * 1024 * 1024; // 4 MiB

// Maximum incoming payload for an icon pack atlas (512x512).
constexpr std::size_t kMaxAtlasPreviewBytes = 2 * 1024 * 1024;     // 2 MiB

// Maximum incoming payload for a single icon preview (160x160).
constexpr std::size_t kMaxIconPreviewBytes = 512 * 1024;          // 512 KiB

// Maximum simultaneously retained uncompressed decoded buffers waiting for GPU upload.
// 4.5 MiB allows 1 full 1280x720 cover (3.68 MiB) or 1 atlas (1 MiB) + icons,
// but strictly prevents stacking multiple uncompressed images in RAM.
constexpr std::size_t kMaxRetainedDecodedBytes = 4718592;         // 4.5 MiB

// Maximum compressed bytes retained in memory across community and icon caches.
constexpr std::size_t kMaxRetainedCompressedBytes = 8 * 1024 * 1024; // 8 MiB

// Maximum total preview memory budget (in-flight reservations + decoded + compressed).
constexpr std::size_t kMaxTotalPreviewLedgerBytes = 12 * 1024 * 1024; // 12 MiB

// ── Submission & Lifecycle Helpers ─────────────────────────────────────────

// Called only by the render thread. A valid future belongs to the sync pass,
// even when the worker has already published its result.
inline bool maySubmit(const std::future<void>& future,
                      std::chrono::steady_clock::time_point retryAfter,
                      std::chrono::steady_clock::time_point now) {
    return !future.valid() && now >= retryAfter;
}

// The caller marks Loading first. A submit exception means no task was queued
// by ThreadPool::submit; restore the previous retryable state under its mutex.
// A stopped pool instead returns a valid exceptional future: sync must reap it.
template <class Submit, class Rollback>
bool submit(Submit&& submitTask, Rollback&& rollback) {
    try {
        std::forward<Submit>(submitTask)();
        return true;
    } catch (const std::bad_alloc&) {
        std::forward<Rollback>(rollback)();
        return false;
    }
}

inline bool occupiesInstalledSlot(bool loading, bool downloaded) {
    return loading || downloaded;
}

// Shared production helper for reaping community preview futures and cleaning buffer/charges
template <typename StatePtr, typename LedgerPtr, typename PhaseType>
void reapCommunityPreviewException(StatePtr state, LedgerPtr ledger, PhaseType failedPhase) {
    std::lock_guard<std::mutex> lk(state->mutex);
    state->phase = failedPhase;
    state->failureCount += 1;
    state->bytes.clear();
    if (state->retainedCompressedBytes > 0) {
        ledger->releaseRetainedCompressed(state->retainedCompressedBytes);
        state->retainedCompressedBytes = 0;
    }
}

// ── Shared Byte-Budget Ledger ──────────────────────────────────────────────

class PreviewByteLedger;

// RAII reservation token held while a download or decode is queued or running.
class ByteReservation {
public:
    ByteReservation(std::shared_ptr<PreviewByteLedger> ledger,
                    std::size_t reservedBytes,
                    std::size_t reservedDecoded)
        : m_ledger(std::move(ledger))
        , m_reservedBytes(reservedBytes)
        , m_reservedDecoded(reservedDecoded) {}

    ~ByteReservation();

    ByteReservation(const ByteReservation&) = delete;
    ByteReservation& operator=(const ByteReservation&) = delete;

    std::size_t reservedBytes() const noexcept { return m_reservedBytes; }
    std::size_t reservedDecoded() const noexcept { return m_reservedDecoded; }

    void release();
    bool commitToRetained(std::size_t compBytes, std::size_t decBytes);

private:
    std::shared_ptr<PreviewByteLedger> m_ledger;
    std::size_t m_reservedBytes = 0;
    std::size_t m_reservedDecoded = 0;
};

class PreviewByteLedger : public std::enable_shared_from_this<PreviewByteLedger> {
public:
    explicit PreviewByteLedger(std::size_t maxTotal = kMaxTotalPreviewLedgerBytes,
                               std::size_t maxDecoded = kMaxRetainedDecodedBytes,
                               std::size_t maxCompressed = kMaxRetainedCompressedBytes)
        : m_maxTotal(maxTotal)
        , m_maxDecoded(maxDecoded)
        , m_maxCompressed(maxCompressed) {}

    // Attempts to reserve memory before starting an async download or decode.
    // Returns nullptr if admitting the request would breach the budget.
    std::shared_ptr<ByteReservation> tryReserve(std::size_t estimatedBytes,
                                               std::size_t estimatedDecoded = 0) {
        std::lock_guard<std::mutex> lk(m_mutex);
        // Safe overflow-checked fit
        const std::size_t estTotal = estimatedBytes + estimatedDecoded;
        if (estTotal < estimatedBytes) return nullptr; // Overflow
        if (m_maxTotal < estTotal || m_totalBytes > m_maxTotal - estTotal)
            return nullptr;

        const std::size_t currComp = m_reservedBytes + m_compressedBytes;
        if (estimatedBytes > 0 && (m_maxCompressed < estimatedBytes || currComp > m_maxCompressed - estimatedBytes))
            return nullptr;

        const std::size_t currDec = m_reservedDecoded + m_decodedBytes;
        if (estimatedDecoded > 0 && (m_maxDecoded < estimatedDecoded || currDec > m_maxDecoded - estimatedDecoded))
            return nullptr;

        m_reservedBytes += estimatedBytes;
        m_reservedDecoded += estimatedDecoded;
        m_totalBytes += estTotal;
        updatePeaksLocked();

        try {
            return std::make_shared<ByteReservation>(shared_from_this(), estimatedBytes, estimatedDecoded);
        } catch (...) {
            m_reservedBytes -= estimatedBytes;
            m_reservedDecoded -= estimatedDecoded;
            m_totalBytes -= estTotal;
            throw;
        }
    }

    // Atomically converts a reservation into retained memory without double-counting.
    bool commitReservationToRetained(std::size_t resComp, std::size_t resDec,
                                     std::size_t actComp, std::size_t actDec) {
        std::lock_guard<std::mutex> lk(m_mutex);
        const std::size_t resTotal = resComp + resDec;
        const std::size_t baseTotal = (m_totalBytes >= resTotal) ? (m_totalBytes - resTotal) : 0;
        const std::size_t actTotal = actComp + actDec;
        if (actTotal < actComp) return false; // Overflow check
        if (m_maxTotal < actTotal || baseTotal > m_maxTotal - actTotal) return false;

        const std::size_t otherCompRes = (m_reservedBytes >= resComp) ? (m_reservedBytes - resComp) : 0;
        const std::size_t otherDecRes = (m_reservedDecoded >= resDec) ? (m_reservedDecoded - resDec) : 0;

        if (actComp > 0 && (m_maxCompressed < actComp || (m_compressedBytes + otherCompRes) > m_maxCompressed - actComp))
            return false;
        if (actDec > 0 && (m_maxDecoded < actDec || (m_decodedBytes + otherDecRes) > m_maxDecoded - actDec))
            return false;

        m_reservedBytes = otherCompRes;
        m_reservedDecoded = otherDecRes;
        m_compressedBytes += actComp;
        m_decodedBytes += actDec;
        m_totalBytes = baseTotal + actTotal;
        updatePeaksLocked();
        return true;
    }

    // Called when a worker finishes and stores actual decoded uncompressed pixels.
    bool acquireRetainedDecoded(std::size_t bytes) {
        std::lock_guard<std::mutex> lk(m_mutex);
        if (m_maxDecoded < bytes || m_decodedBytes > m_maxDecoded - bytes ||
            m_maxTotal < bytes || m_totalBytes > m_maxTotal - bytes) {
            return false;
        }
        m_decodedBytes += bytes;
        m_totalBytes += bytes;
        updatePeaksLocked();
        return true;
    }

    void releaseRetainedDecoded(std::size_t bytes) {
        std::lock_guard<std::mutex> lk(m_mutex);
        m_decodedBytes = (bytes >= m_decodedBytes) ? 0 : (m_decodedBytes - bytes);
        m_totalBytes = (bytes >= m_totalBytes) ? 0 : (m_totalBytes - bytes);
    }

    // Called when a worker finishes and stores actual downloaded compressed bytes.
    bool acquireRetainedCompressed(std::size_t bytes) {
        std::lock_guard<std::mutex> lk(m_mutex);
        if (m_maxCompressed < bytes || m_compressedBytes > m_maxCompressed - bytes ||
            m_maxTotal < bytes || m_totalBytes > m_maxTotal - bytes) {
            return false;
        }
        m_compressedBytes += bytes;
        m_totalBytes += bytes;
        updatePeaksLocked();
        return true;
    }

    void releaseRetainedCompressed(std::size_t bytes) {
        std::lock_guard<std::mutex> lk(m_mutex);
        m_compressedBytes = (bytes >= m_compressedBytes) ? 0 : (m_compressedBytes - bytes);
        m_totalBytes = (bytes >= m_totalBytes) ? 0 : (m_totalBytes - bytes);
    }

    bool canRetainCompressed(std::size_t bytes) const {
        std::lock_guard<std::mutex> lk(m_mutex);
        if (m_maxCompressed < bytes || m_compressedBytes > m_maxCompressed - bytes) return false;
        if (m_maxTotal < bytes || m_totalBytes > m_maxTotal - bytes) return false;
        return true;
    }

    // Current levels
    std::size_t currentReservedBytes() const {
        std::lock_guard<std::mutex> lk(m_mutex);
        return m_reservedBytes + m_reservedDecoded;
    }
    std::size_t currentDecodedBytes() const {
        std::lock_guard<std::mutex> lk(m_mutex);
        return m_decodedBytes;
    }
    std::size_t currentCompressedBytes() const {
        std::lock_guard<std::mutex> lk(m_mutex);
        return m_compressedBytes;
    }
    std::size_t currentTotalBytes() const {
        std::lock_guard<std::mutex> lk(m_mutex);
        return m_totalBytes;
    }

    // Peak levels for verification and telemetry
    std::size_t peakTotalBytes() const {
        std::lock_guard<std::mutex> lk(m_mutex);
        return m_peakTotal;
    }
    std::size_t peakDecodedBytes() const {
        std::lock_guard<std::mutex> lk(m_mutex);
        return m_peakDecoded;
    }
    std::size_t peakCompressedBytes() const {
        std::lock_guard<std::mutex> lk(m_mutex);
        return m_peakCompressed;
    }

    void resetPeaks() {
        std::lock_guard<std::mutex> lk(m_mutex);
        m_peakTotal = m_totalBytes;
        m_peakDecoded = m_decodedBytes;
        m_peakCompressed = m_compressedBytes;
    }

private:
    friend class ByteReservation;

    void releaseReservation(std::size_t bytes, std::size_t decoded) {
        std::lock_guard<std::mutex> lk(m_mutex);
        m_reservedBytes = (bytes >= m_reservedBytes) ? 0 : (m_reservedBytes - bytes);
        m_reservedDecoded = (decoded >= m_reservedDecoded) ? 0 : (m_reservedDecoded - decoded);
        const std::size_t totalRel = bytes + decoded;
        m_totalBytes = (totalRel >= m_totalBytes) ? 0 : (m_totalBytes - totalRel);
    }

    void updatePeaksLocked() {
        if (m_totalBytes > m_peakTotal) m_peakTotal = m_totalBytes;
        if (m_decodedBytes > m_peakDecoded) m_peakDecoded = m_decodedBytes;
        if (m_compressedBytes > m_peakCompressed) m_peakCompressed = m_compressedBytes;
    }

    mutable std::mutex m_mutex;
    const std::size_t m_maxTotal;
    const std::size_t m_maxDecoded;
    const std::size_t m_maxCompressed;

    std::size_t m_reservedBytes = 0;
    std::size_t m_reservedDecoded = 0;
    std::size_t m_decodedBytes = 0;
    std::size_t m_compressedBytes = 0;
    std::size_t m_totalBytes = 0;

    std::size_t m_peakTotal = 0;
    std::size_t m_peakDecoded = 0;
    std::size_t m_peakCompressed = 0;
};

inline ByteReservation::~ByteReservation() {
    release();
}

inline void ByteReservation::release() {
    if (m_ledger && (m_reservedBytes > 0 || m_reservedDecoded > 0)) {
        m_ledger->releaseReservation(m_reservedBytes, m_reservedDecoded);
        m_reservedBytes = 0;
        m_reservedDecoded = 0;
    }
}

inline bool ByteReservation::commitToRetained(std::size_t compBytes, std::size_t decBytes) {
    if (m_ledger) {
        const bool ok = m_ledger->commitReservationToRetained(m_reservedBytes, m_reservedDecoded, compBytes, decBytes);
        if (ok) {
            m_reservedBytes = 0;
            m_reservedDecoded = 0;
        }
        return ok;
    }
    return false;
}

// Backward-compatible Reservation helper wrapping atomic flag or byte reservation
class Reservation {
public:
    explicit Reservation(std::shared_ptr<std::atomic<bool>> occupied) : m_occupied(std::move(occupied)) {}
    ~Reservation() { if (m_occupied) m_occupied->store(false); }
    Reservation(const Reservation&) = delete;
    Reservation& operator=(const Reservation&) = delete;
private:
    std::shared_ptr<std::atomic<bool>> m_occupied;
};

inline std::shared_ptr<Reservation> reserve(const std::shared_ptr<std::atomic<bool>>& occupied) {
    bool expected = false;
    if (!occupied->compare_exchange_strong(expected, true)) return {};
    try { return std::make_shared<Reservation>(occupied); }
    catch (...) { occupied->store(false); throw; }
}

} // namespace themeshop::preview
