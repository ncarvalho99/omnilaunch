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

}  // namespace switchu::menu::game_art
