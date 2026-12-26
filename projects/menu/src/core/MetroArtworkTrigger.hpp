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

// What the scraper reports when it goes idle (SteamGridDbManager::Status).
// The scraper does not expose a service-stop flag, so a stop is recognised by
//   - finished with completed < total: the loop broke out early, which happens
//     on a service-level rejection (401/403/429) and on a cancel; or
//   - the message the scraper writes when it stops on such a rejection
//     (SteamGridDbManager.cpp, "Scan stopped: ..."), which also covers a
//     one-title run, where completed == total after the title is counted as
//     deferred.
struct RunEnd {
    bool finished = false;
    int completed = 0;
    int total = 0;
    std::string_view message;
};

constexpr bool startsWith(std::string_view text, std::string_view prefix) noexcept {
    return text.size() >= prefix.size() && text.substr(0, prefix.size()) == prefix;
}

constexpr bool endedEarly(const RunEnd& end) noexcept {
    return end.finished &&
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

// Per-session memory that keeps automatic triggers from repeating network work.
class Session {
public:
    // A title already submitted this session is not submitted again by an
    // automatic trigger (a title with no match would otherwise be searched again
    // on every Metro context rebuild). An explicit trigger is always honoured.
    bool attempted(std::uint64_t titleId) const { return attempted_.count(titleId) != 0; }
    void markAttempted(std::uint64_t titleId) { attempted_.insert(titleId); }

    // A service-level stop blocks automatic triggers until the next explicit one.
    bool blocked() const { return blocked_; }
    void clearBlock() { blocked_ = false; }

    // Called once per finished run. Returns true when the queued titles may be
    // submitted; false when the run stopped early, in which case the queue is
    // cleared and automatic submission stays blocked.
    bool noteRunEnd(const RunEnd& end, PendingQueue& queue) {
        if (!endedEarly(end)) return true;
        blocked_ = true;
        queue.clear();
        attempted_.clear();  // the next explicit trigger may retry everything
        return false;
    }

private:
    std::unordered_set<std::uint64_t> attempted_;
    bool blocked_ = false;
};

// One trigger decision. Updates the session but never the queue: the caller
// enqueues on Action::Queued so it can log and handle a refused start.
inline Decision decide(Session& session, const PendingQueue& queue, std::uint64_t titleId,
                       Need need, Origin origin, bool schedulerIdle) {
    if (titleId == 0) return {Action::Skip, "no-title"};
    if (need == Need::None) return {Action::Skip, "not-needed"};
    if (origin == Origin::Explicit) {
        session.clearBlock();
    } else {
        if (session.blocked()) return {Action::Skip, "blocked"};
        if (session.attempted(titleId)) return {Action::Skip, "attempted"};
    }
    if (!schedulerIdle) {
        if (queue.contains(titleId)) return {Action::Skip, "already-queued"};
        session.markAttempted(titleId);
        return {Action::Queued, ""};
    }
    session.markAttempted(titleId);
    return {Action::Start, ""};
}

}  // namespace switchu::menu::metro_art
