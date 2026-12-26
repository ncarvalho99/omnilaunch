#pragma once

// Pure request-state decisions for the artwork of expanded game tiles. Standard headers only, so the whole policy
// is host-tested.
//
// WiiUMenuApp keeps ONE decode in flight. A scrape that finishes for a
// title invalidates the title's textures, which only flags the in-flight decode
// as cancelled, and then asks for the title again. The old dedupe treated the
// cancelled decode as "already requested", and the poll dropped it when it
// ended, so nothing decoded the new artwork. The ledger below makes the second
// request survive: it is remembered while the cancelled decode is still
// running, and honoured exactly once when that decode ends. The cancelled
// pixels are never published; a fresh decode is queued.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace switchu::menu::game_art {

enum class EnsureAction {
    Ignore,  // a live decode, an upload or a queue entry already covers the title
    Queue,   // nothing covers it: queue a decode now
    Defer    // a CANCELLED decode of this title is still running: decode again after it ends
};

// What the app knows when a title is requested.
struct EnsureState {
    bool decodeActive = false;     // a decode is in flight (m_gameArtworkDecode)
    std::uint64_t decodeTitle = 0;
    bool decodeCancelled = false;  // its cancelled flag is set
    bool readyActive = false;      // a finished decode awaits upload (m_gameArtworkReady)
    std::uint64_t readyTitle = 0;
    bool queued = false;           // the title is already in the decode queue
};

constexpr EnsureAction decideEnsure(std::uint64_t titleId, const EnsureState& state) noexcept {
    if (titleId == 0) return EnsureAction::Ignore;
    if (state.decodeActive && state.decodeTitle == titleId)
        return state.decodeCancelled ? EnsureAction::Defer : EnsureAction::Ignore;
    if (state.readyActive && state.readyTitle == titleId) return EnsureAction::Ignore;
    if (state.queued) return EnsureAction::Ignore;
    return EnsureAction::Queue;
}

// Remembers requests made while the title's decode was already cancelled.
class RequestLedger {
public:
    // Applies decideEnsure() and records a deferral (once per title).
    EnsureAction ensure(std::uint64_t titleId, const EnsureState& state) {
        const EnsureAction action = decideEnsure(titleId, state);
        if (action == EnsureAction::Defer && !deferred(titleId)) deferred_.push_back(titleId);
        return action;
    }

    struct Completion {
        bool publish = false;  // the decode ran to the end uncancelled: upload its pixels
        bool requeue = false;  // cancelled, but the title was requested again: decode it again
    };

    // The in-flight decode of `titleId` ended. A failed decode drops the request
    // so a broken file cannot loop; a cancelled one never publishes.
    Completion finish(std::uint64_t titleId, bool cancelled, bool failed = false) {
        Completion done;
        const bool wasDeferred = take(titleId);
        if (titleId == 0 || failed) return done;
        if (!cancelled) done.publish = true;
        else done.requeue = wasDeferred;
        return done;
    }

    // Drops the deferrals of titles the caller no longer wants (page retention).
    template <class Keep>
    void retain(const Keep& keep) {
        deferred_.erase(std::remove_if(deferred_.begin(), deferred_.end(),
                                       [&keep](std::uint64_t id) { return !keep(id); }),
                        deferred_.end());
    }

    bool deferred(std::uint64_t titleId) const {
        return std::find(deferred_.begin(), deferred_.end(), titleId) != deferred_.end();
    }
    std::size_t size() const { return deferred_.size(); }

private:
    bool take(std::uint64_t titleId) {
        const auto it = std::find(deferred_.begin(), deferred_.end(), titleId);
        if (it == deferred_.end()) return false;
        deferred_.erase(it);
        return true;
    }
    std::vector<std::uint64_t> deferred_;
};

// One place decides what a scrape of these titles needs: the search title a
// marked port carries. The manual path and the Metro automatic trigger both go
// through it, so neither can submit a port the scraper would skip as an unmarked
// homebrew. `Entry` needs `titleId` and `customSearchTitle`.
template <class Entry, class IsPort, class SearchTitle>
void applyPortScrapeInputs(std::vector<Entry>& apps, const IsPort& isPort,
                           const SearchTitle& searchTitle) {
    for (auto& app : apps) {
        if (isPort(app.titleId)) app.customSearchTitle = searchTitle(app.titleId);
    }
}

// The titles one scrape run already published and handled. The
// per-title completion path invalidates the old pixels and starts a fresh decode
// as soon as the scraper reports the title; the batch-end sweep used to repeat
// that for every resident, decoding or upload-ready title, erasing a title that
// had already finished and decoding it a second time. The sweep now only
// invalidates titles this run has not handled yet, so a title that finished
// early keeps its fresh texture and is decoded once.
class RunPublications {
public:
    void beginRun() { handled_.clear(); }

    void handled(std::uint64_t titleId) {
        if (titleId == 0 || isHandled(titleId)) return;
        handled_.push_back(titleId);
    }

    bool isHandled(std::uint64_t titleId) const {
        return std::find(handled_.begin(), handled_.end(), titleId) != handled_.end();
    }

    // The subset of `ids` the batch-end sweep still has to invalidate.
    template <class Ids>
    std::vector<std::uint64_t> unhandled(const Ids& ids) const {
        std::vector<std::uint64_t> out;
        for (const std::uint64_t id : ids) {
            if (!isHandled(id)) out.push_back(id);
        }
        return out;
    }

    template <class Keep>
    void retain(const Keep& keep) {
        handled_.erase(std::remove_if(handled_.begin(), handled_.end(),
                                      [&keep](std::uint64_t id) { return !keep(id); }),
                       handled_.end());
    }

    std::size_t size() const { return handled_.size(); }

private:
    std::vector<std::uint64_t> handled_;
};

// Bounded per-title backoff after a decode exception. A failed
// decode used to clear the job, and the next frame requested the same title
// again, so a file that always throws could repeat allocations and logs every
// frame. Failures now space retries by a growing frame delay (1, 2, 4, ...) up to
// a cap, and the budget is finite: after kMaxFailures the title keeps its
// fallback until an artwork invalidation or a source change resets it. The
// policy is pure, so the caller owns the frame clock and the logging.
class DecodeBackoff {
public:
    static constexpr unsigned kMaxFailures = 4;
    static constexpr std::uint64_t kMaxDelayFrames = 8;

    // Records one failed decode of `titleId` at `frame`. Returns the frame at
    // which the title may be requested again, or 0 when the budget is spent.
    std::uint64_t noteFailure(std::uint64_t titleId, std::uint64_t frame) {
        if (titleId == 0) return 0;
        Entry* entry = find(titleId);
        if (entry == nullptr) {
            entries_.push_back(Entry{titleId, 0, 0});
            entry = &entries_.back();
        }
        ++entry->failures;
        if (entry->failures >= kMaxFailures) {
            entry->exhausted = true;
            return 0;
        }
        std::uint64_t delay = 1;
        for (unsigned i = 1; i < entry->failures && delay < kMaxDelayFrames; ++i)
            delay *= 2;
        if (delay > kMaxDelayFrames) delay = kMaxDelayFrames;
        entry->retryFrame = frame + delay;
        return entry->retryFrame;
    }

    bool canRequest(std::uint64_t titleId, std::uint64_t frame) const {
        const Entry* entry = find(titleId);
        if (entry == nullptr) return true;
        if (entry->exhausted) return false;
        return frame >= entry->retryFrame;
    }

    unsigned failures(std::uint64_t titleId) const {
        const Entry* entry = find(titleId);
        return entry ? entry->failures : 0;
    }

    bool exhausted(std::uint64_t titleId) const {
        const Entry* entry = find(titleId);
        return entry != nullptr && entry->exhausted;
    }

    // Called when the title's artwork is invalidated or its source changes.
    void reset(std::uint64_t titleId) {
        entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                      [titleId](const Entry& e) { return e.titleId == titleId; }),
                       entries_.end());
    }

    // The page-retention path drops titles that left the screen.
    template <class Keep>
    void retain(const Keep& keep) {
        entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                      [&keep](const Entry& e) { return !keep(e.titleId); }),
                       entries_.end());
    }

    std::size_t size() const { return entries_.size(); }

private:
    struct Entry {
        std::uint64_t titleId = 0;
        unsigned failures = 0;
        std::uint64_t retryFrame = 0;
        bool exhausted = false;
    };

    Entry* find(std::uint64_t titleId) {
        for (auto& entry : entries_) {
            if (entry.titleId == titleId) return &entry;
        }
        return nullptr;
    }
    const Entry* find(std::uint64_t titleId) const {
        for (const auto& entry : entries_) {
            if (entry.titleId == titleId) return &entry;
        }
        return nullptr;
    }

    std::vector<Entry> entries_;
};

// One path for every edit of a title's scrape inputs.
// The caller runs this under the same per-title publication guard the scraper's
// final generation check uses, and `advanceBinding` bumps the generation inside
// it, so a running job either observes the new generation before publishing or
// fails its final guard. The title-only forget drops the automatic attempt
// without unblocking the scheduler, and the config is saved only after the input
// and the generation are both updated.
template <class UpdateInput, class AdvanceBinding, class ForgetAttempt, class SaveConfig>
void applyScrapeInputEdit(UpdateInput&& updateInput, AdvanceBinding&& advanceBinding,
                          ForgetAttempt&& forgetAttempt, SaveConfig&& saveConfig) {
    updateInput();
    advanceBinding();
    forgetAttempt();
    saveConfig();
}

}  // namespace switchu::menu::game_art
