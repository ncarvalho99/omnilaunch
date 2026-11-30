#pragma once

// Allocation-free admission/retention policy. Production wiring: GpuDevice.cpp
// owns one constant-initialised instance (see AllocationTelemetryReport.hpp for
// the record builders, formatter and drain used by that call site).
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>
#include <utility>

namespace nxui::allocation_telemetry {

enum class Kind : std::uint8_t { Attempt, Failure };
// Appended only: values are not persisted, but keep existing ones stable.
enum class Category : std::uint8_t { Image, PoolChunk, UploadStaging, Other,
                                     PoolImage, ArenaImage, ArenaChunk, FrameDump, Offscreen };
enum class Cause : std::uint8_t { None, BudgetRefused, BackingUnavailable, DriverFailure, Other,
                                  PoolExhausted, QueueFault };
struct Record {
    Kind kind;
    Category category;
    Cause cause;
    std::uint64_t requested;
    std::uint64_t imageUsed;
    std::uint64_t imageBudget;
    std::uint32_t alignment;
    std::uint32_t frame;   // GpuDevice trace frame at the moment of recording
};
static_assert(std::is_trivially_copyable_v<Record>);

// Single attempt only: no spin and no lock held during any external callback.
class TryLock {
public:
    bool try_lock() noexcept { return !flag_.test_and_set(std::memory_order_acquire); }
    void unlock() noexcept { flag_.clear(std::memory_order_release); }
private:
    std::atomic_flag flag_ = ATOMIC_FLAG_INIT;
};

// Rate parameters are per-kind and count submissions that acquired the lock.
// first=1, every=0 means first only; every=1 admits all after first.
struct Rate { std::uint32_t first; std::uint32_t every; };
struct Counts {
    std::uint64_t attempts = 0, failures = 0;
    std::uint64_t attemptSampledOut = 0, failureSampledOut = 0;
    std::uint64_t attemptOverflow = 0, failureOverflow = 0;
};
struct Snapshot {
    Counts counts;
    std::size_t attemptsPending, failuresPending;
    // Modulo 2^32, including failed snapshot/pop acquisitions. These counters
    // are individually atomic, not a transaction with the locked snapshot.
    std::uint32_t attemptContention, failureContention, consumerContention;
};
enum class Result { Accepted, SampledOut, Full, Contended };
enum class PopResult { Item, Empty, Contended };

namespace detail {
inline void increment(std::uint64_t& n) noexcept {
    if (n != std::numeric_limits<std::uint64_t>::max()) ++n;
}
class Sampler {
public:
    constexpr explicit Sampler(Rate r) noexcept : rate_(r) {}
    bool admit() noexcept {
        if (firstSeen_ < rate_.first) { ++firstSeen_; return true; }
        if (!rate_.every) return false;
        if (++phase_ == rate_.every) { phase_ = 0; return true; }
        return false;
    }
private:
    Rate rate_;
    std::uint32_t firstSeen_ = 0, phase_ = 0;
};
template <std::size_t N> class Queue {
    static_assert(N > 0);
public:
    bool push(const Record& r) noexcept {
        if (count_ == N) return false;
        slots_[(head_ + count_) % N] = r;
        ++count_;
        return true;
    }
    bool pop(Record& r) noexcept {
        if (!count_) return false;
        r = slots_[head_]; head_ = (head_ + 1) % N; --count_;
        return true;
    }
    std::size_t size() const noexcept { return count_; }
private:
    std::array<Record, N> slots_{};
    std::size_t head_ = 0, count_ = 0;
};
} // namespace detail

// Lock policy is injectable solely to exercise contention deterministically.
// Lock must provide noexcept try_lock/unlock and mutual exclusion. Instantiate
// one policy per producer domain; lifetime and destruction require quiescence.
// The 32-bit atomic contention counters wrap modulo 2^32, never saturate.
// Failure FIFO drops NEW records when full; attempts cannot evict failures.
// Snapshot is best effort and can fail; no sink/format/durability is implied.
template <std::size_t Attempts, std::size_t Failures, class Lock = TryLock>
class Policy {
    static_assert(std::atomic<std::uint32_t>::is_always_lock_free,
                  "contention accounting requires lock-free 32-bit atomics");
    static_assert(noexcept(std::declval<Lock&>().try_lock()));
    static_assert(noexcept(std::declval<Lock&>().unlock()));
public:
    constexpr explicit Policy(Rate attemptRate = {8, 64}, Rate failureRate = {8, 64}) noexcept
        : attemptSampler_(attemptRate), failureSampler_(failureRate) {}
    Result record(const Record& r) noexcept {
        const bool failure = r.kind == Kind::Failure;
        if (!lock_.try_lock()) {
            (failure ? failureContention_ : attemptContention_).fetch_add(1, std::memory_order_relaxed);
            return Result::Contended;
        }
        auto& total = failure ? counts_.failures : counts_.attempts;
        auto& sampled = failure ? counts_.failureSampledOut : counts_.attemptSampledOut;
        auto& overflow = failure ? counts_.failureOverflow : counts_.attemptOverflow;
        detail::increment(total);
        const bool admitted = failure ? failureSampler_.admit() : attemptSampler_.admit();
        Result result;
        if (!admitted) { detail::increment(sampled); result = Result::SampledOut; }
        else if (!(failure ? failures_.push(r) : attempts_.push(r))) {
            detail::increment(overflow); result = Result::Full;
        } else result = Result::Accepted;
        lock_.unlock();
        return result;
    }
    PopResult pop(Record& out) noexcept {
        if (!lock_.try_lock()) {
            consumerContention_.fetch_add(1, std::memory_order_relaxed);
            return PopResult::Contended;
        }
        const bool found = failures_.pop(out) || attempts_.pop(out);
        lock_.unlock();
        return found ? PopResult::Item : PopResult::Empty;
    }
    bool snapshot(Snapshot& out) noexcept {
        if (!lock_.try_lock()) {
            consumerContention_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        out = {counts_, attempts_.size(), failures_.size(),
               attemptContention_.load(std::memory_order_relaxed),
               failureContention_.load(std::memory_order_relaxed),
               consumerContention_.load(std::memory_order_relaxed)};
        lock_.unlock();
        return true;
    }
private:
    Lock lock_{};
    detail::Queue<Attempts> attempts_;
    detail::Queue<Failures> failures_;
    detail::Sampler attemptSampler_, failureSampler_;
    Counts counts_{};
    std::atomic<std::uint32_t> attemptContention_{0}, failureContention_{0}, consumerContention_{0};
};
} // namespace nxui::allocation_telemetry
