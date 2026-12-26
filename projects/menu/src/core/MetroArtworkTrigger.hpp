#pragma once

// Pure decision logic for the artwork that an expanded Metro tile needs.
//
// No Switch, nxui, SteamGridDB or filesystem dependency: the caller probes the
// files and passes the results in, so the whole policy is host-testable
// (host-tested).
//
// What a tile draws (IconGrid.cpp, Metro tile drawing):
//   2x1 -> hero (+ optional logo), falling back to a centred square icon;
//   2x2 -> the high-resolution icon, falling back to the standard icon;
//   1x1 -> the standard icon, no scraped artwork.
// The previous gate (SteamGridDbManager::hasArtwork) was satisfied by ANY of
// hero, logo or cover, so a title that only had a cover never started the
// scrape for the hero a 2x1 tile draws.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace switchu::menu::metro_art {

enum class Need { None, Hero, Icon };

struct NeedInput {
    int spanW = 1;
    int spanH = 1;
    bool heroValid = false;  // probeArtwork(heroPath, Hero) == Valid
    bool iconValid = false;  // probeArtwork(iconPath, Icon) == Valid
    bool proxy = true;       // no personal key: the proxy backend serves hero and cover only
};

// 2x1 needs a scrape exactly when there is no valid hero. 2x2 needs one exactly
// when there is no valid icon AND a personal key exists (the proxy never
// requests an icon, so a scrape could not change the outcome and would only
// repeat network work). 1x1 and any other span never need one.
constexpr Need neededKind(const NeedInput& in) noexcept {
    if (in.spanW == 2 && in.spanH == 1)
        return in.heroValid ? Need::None : Need::Hero;
    if (in.spanW == 2 && in.spanH == 2)
        return (in.iconValid || in.proxy) ? Need::None : Need::Icon;
    return Need::None;
}

constexpr const char* needName(Need need) noexcept {
    switch (need) {
        case Need::Hero: return "hero";
        case Need::Icon: return "icon";
        default: return "none";
    }
}

// Deduplicating, insertion-ordered queue of title IDs waiting for the scraper.
class PendingQueue {
public:
    // True when the title was added (zero and duplicates are refused).
    bool enqueue(std::uint64_t titleId) {
        if (titleId == 0 || contains(titleId)) return false;
        ids_.push_back(titleId);
        return true;
    }
    bool contains(std::uint64_t titleId) const {
        return std::find(ids_.begin(), ids_.end(), titleId) != ids_.end();
    }
    void remove(std::uint64_t titleId) {
        ids_.erase(std::remove(ids_.begin(), ids_.end(), titleId), ids_.end());
    }
    // The whole queue as one batch, only while the scraper is idle.
    std::vector<std::uint64_t> takeBatch(bool schedulerIdle) {
        if (!schedulerIdle) return {};
        return std::exchange(ids_, {});
    }
    void clear() { ids_.clear(); }
    std::size_t size() const { return ids_.size(); }
    bool empty() const { return ids_.empty(); }

private:
    std::vector<std::uint64_t> ids_;
};

// What the scraper reports (SteamGridDbManager::Status). The scraper does not
// expose a typed stop reason, so an early end is recognised by
//   - finished with completed < total: the loop broke out early, which happens
//     on a service-level rejection (401/403/429) and on a cancel; or
//   - the message the scraper writes when it stops on such a rejection
//     (SteamGridDbManager.cpp, "Scan stopped: ..."), which also covers a
//     one-title run, where completed == total after the title is counted as
//     deferred.
// Known limit: a cancel observed during the LAST title still reports
// "Scan complete" and cannot be told apart without a scraper change.
struct RunEnd {
    bool finished = false;
    bool running = false;
    int completed = 0;
    int total = 0;
    std::string_view message;
    std::uint64_t revision = 0;  // Status::revision; identifies one terminal result
};

constexpr bool startsWith(std::string_view text, std::string_view prefix) noexcept {
    return text.size() >= prefix.size() && text.substr(0, prefix.size()) == prefix;
}

constexpr bool endedEarly(const RunEnd& end) noexcept {
    return end.finished && !end.running &&
           (end.completed < end.total || startsWith(end.message, "Scan stopped:"));
}

enum class Origin {
    Explicit,  // the user changed a tile size
    Boot       // the menu rebuilt its Metro context and revisits configured spans
};

enum class Action { Start, Queued, Skip };

struct Decision {
    Action action = Action::Skip;
    const char* reason = "";  // meaningful for Skip
};

constexpr const char* actionName(Action action) noexcept {
    switch (action) {
        case Action::Start: return "start";
        case Action::Queued: return "queued";
        default: return "skip";
    }
}

// Owns the whole automatic-acquisition policy for one menu session:
//  - one run is in flight at most, and its terminal result is consumed exactly
//    once (by Status::revision) before any other batch may start;
//  - requests made while the scraper is busy (or a terminal result is still
//    unconsumed, or a manual run owns the scraper) are queued, not dropped;
//  - a title counts as attempted only after the scraper accepted it, so a title
//    that never reached the scraper can be retried by a later rebuild;
//  - a run that ended early clears the queue and blocks automatic submission
//    until the next explicit trigger.
class Scheduler {
public:
    struct Terminal {
        bool handled = false;                 // a new terminal result was consumed
        bool ownedRun = false;                // it ended the run this scheduler started
        std::vector<std::uint64_t> runTitles; // that run's titles (reload them)
        bool stoppedEarly = false;
    };

    // The scraper may take a new automatic batch only when it is not running,
    // no manual run owns it, and the previous automatic run was consumed.
    bool idle(bool scraperRunning, bool manualActive) const {
        return !scraperRunning && !manualActive && !runActive_;
    }

    // One trigger decision. Queues the title itself on Action::Queued; on
    // Action::Start the caller collects it into a batch and reports the outcome
    // with started() or startRefused().
    Decision trigger(std::uint64_t titleId, Need need, Origin origin,
                     bool scraperRunning, bool manualActive) {
        if (titleId == 0) return {Action::Skip, "no-title"};
        if (need == Need::None) return {Action::Skip, "not-needed"};
        if (origin == Origin::Explicit) {
            blocked_ = false;
        } else {
            if (blocked_) return {Action::Skip, "blocked"};
            if (attempted_.count(titleId)) return {Action::Skip, "attempted"};
        }
        if (!idle(scraperRunning, manualActive)) {
            if (queue_.contains(titleId)) return {Action::Skip, "already-queued"};
            queue_.enqueue(titleId);
            return {Action::Queued, ""};
        }
        queue_.remove(titleId);
        return {Action::Start, ""};
    }

    // The scraper accepted the batch.
    void started(const std::vector<std::uint64_t>& ids) {
        for (const std::uint64_t id : ids) attempted_.insert(id);
        runTitles_ = ids;
        runActive_ = true;
    }
    // The scraper refused it (it started in the meantime): nothing was attempted.
    void startRefused(const std::vector<std::uint64_t>& ids) {
        for (const std::uint64_t id : ids) queue_.enqueue(id);
    }

    // The title's eligibility changed (marked or unmarked as a port): an earlier
    // attempt says nothing about the new state, so the next trigger may act on it.
    // Only the recorded attempt is forgotten; the queue and the block flag are not.
    void forgetAttempt(std::uint64_t titleId) { attempted_.erase(titleId); }

    // A manual run took over the scraper before this run's terminal result was
    // consumed: the result now visible is not ours. Returns the run's titles so
    // the caller still reloads their artwork.
    std::vector<std::uint64_t> abandonRun() {
        runActive_ = false;
        return std::exchange(runTitles_, {});
    }

    // Consumes a terminal scraper result exactly once. Runs for manual runs
    // too, so a service rejection recorded by any run blocks automatic work.
    Terminal onStatus(const RunEnd& end) {
        Terminal t;
        if (!end.finished || end.running || end.revision == handledRevision_) return t;
        handledRevision_ = end.revision;
        t.handled = true;
        if (runActive_) {
            t.ownedRun = true;
            t.runTitles = std::exchange(runTitles_, {});
            runActive_ = false;
        }
        t.stoppedEarly = endedEarly(end);
        if (t.stoppedEarly) {
            blocked_ = true;
            queue_.clear();
            attempted_.clear();  // the next explicit trigger may retry everything
        }
        return t;
    }

    // The queued titles as one batch, only when the scraper may take it.
    std::vector<std::uint64_t> takeQueued(bool scraperRunning, bool manualActive) {
        return queue_.takeBatch(idle(scraperRunning, manualActive) && !blocked_);
    }

    bool runActive() const { return runActive_; }
    bool blocked() const { return blocked_; }
    bool attempted(std::uint64_t titleId) const { return attempted_.count(titleId) != 0; }
    std::size_t queued() const { return queue_.size(); }
    bool isQueued(std::uint64_t titleId) const { return queue_.contains(titleId); }

private:
    PendingQueue queue_;
    std::unordered_set<std::uint64_t> attempted_;
    std::vector<std::uint64_t> runTitles_;
    bool runActive_ = false;
    bool blocked_ = false;
    std::uint64_t handledRevision_ = 0;
};

}  // namespace switchu::menu::metro_art
