#pragma once

#include "ArtworkCache.hpp"
#include "SteamGridDbManager.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>

namespace steamgriddb::artwork {

// Serializes cancellation with sidecar publication for one decode job.
//
// Lock order: commit() takes SteamGridDbManager::TitleGuard first, then this
// gate's mutex; cancel() takes only the gate mutex, never TitleGuard. No path
// takes the gate mutex before TitleGuard, and TitleGuard is never taken on the
// UI thread.
//
// Invariant: after cancel() returns, commit() on this gate never calls publish.
// A commit already inside publish holds the mutex until publish() returns, so
// cancel() waits for that publication to finish before it can set the flag and
// return.
class ArtworkPublicationGate {
public:
    ArtworkPublicationGate() = default;
    ArtworkPublicationGate(const ArtworkPublicationGate&) = delete;
    ArtworkPublicationGate& operator=(const ArtworkPublicationGate&) = delete;

    // Lock-free read for the decode loops and existing read sites.
    bool cancelled() const {
        return m_cancelled.load(std::memory_order_acquire);
    }

    // Observation seam for host tests: commit() calls this after the cancelled
    // fast-path check and before taking TitleGuard. It runs without either lock
    // held, is empty in production, and must be set before concurrent use. It
    // must not call cancel() or commit() on this gate.
    void setAfterFastPathCheck(std::function<void()> observer) {
        m_afterFastPathCheck = std::move(observer);
    }

    // Sets cancelled under the gate mutex and returns its previous value,
    // replacing the old exchange(true). If the mutex is held (for example by a
    // publication), the failed try-lock is counted before blocking on it.
    bool cancel() {
        std::unique_lock<std::mutex> lock(m_mutex, std::try_to_lock);
        if (!lock.owns_lock()) {
            m_contendedCancels.fetch_add(1, std::memory_order_relaxed);
            lock.lock();
        }
        return m_cancelled.exchange(true, std::memory_order_acq_rel);
    }

    bool commit(std::uint64_t titleId, std::uint64_t expectedGeneration,
                const PublishAction& publish) {
        if (cancelled()) return false;
        if (m_afterFastPathCheck) m_afterFastPathCheck();
        SteamGridDbManager::TitleGuard titleGuard(titleId);
        std::lock_guard<std::mutex> lock(m_mutex);
        if (cancelled()) return false;
        if (SteamGridDbManager::currentBindingGeneration(titleId) != expectedGeneration)
            return false;
        return publish();
    }

    // Observation seam: counts cancel() calls that had to wait for this gate's
    // mutex. It is not logging or telemetry and does not affect the caller.
    std::uint64_t contendedCancels() const {
        return m_contendedCancels.load(std::memory_order_acquire);
    }

private:
    std::mutex m_mutex;
    std::atomic<bool> m_cancelled{false};
    std::atomic<std::uint64_t> m_contendedCancels{0};
    std::function<void()> m_afterFastPathCheck;
};

} // namespace steamgriddb::artwork
