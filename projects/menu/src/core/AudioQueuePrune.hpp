#pragma once

#include <cstddef>
#include <string>
#include <unordered_set>
#include <vector>

// Pure queue bookkeeping for AudioManager::pruneMissingTracks. No SDL, no locks,
// no I/O, so the real algorithm runs in host unit test suites.
namespace audioqueue {

struct PrunePlan {
    bool apply = false;          // false: leave the queue untouched
    std::vector<int> oldToNew;   // -1 for removed tracks
    std::vector<std::size_t> keptOld; // old indexes, in order, that survive
    int newCurrent = -1;
};

// `current` is the index of the playing track or -1. The plan refuses (apply ==
// false) when nothing would be removed or when the playing track is among the
// removed ones: the caller ends the session instead of detaching a live handle.
inline PrunePlan planPrune(const std::vector<std::string>& paths, int current,
                           const std::vector<std::string>& survivorPaths) {
    PrunePlan plan;
    plan.oldToNew.assign(paths.size(), -1);
    const std::unordered_set<std::string> survivors(survivorPaths.begin(), survivorPaths.end());
    const bool hasCurrent = current >= 0 && current < static_cast<int>(paths.size());
    for (std::size_t i = 0; i < paths.size(); ++i) {
        if (survivors.count(paths[i]) == 0)
            continue;
        plan.oldToNew[i] = static_cast<int>(plan.keptOld.size());
        if (hasCurrent && static_cast<int>(i) == current)
            plan.newCurrent = plan.oldToNew[i];
        plan.keptOld.push_back(i);
    }
    if (paths.empty() || plan.keptOld.size() == paths.size() || (hasCurrent && plan.newCurrent < 0))
        return plan; // apply stays false
    plan.apply = true;
    return plan;
}

// Keep the relative shuffle order of surviving tracks. `pos` indexes the entry
// that is playing, so it follows that entry; it is never removed while a track
// plays (planPrune refuses). With nothing playing and its entry gone, pos is 0.
inline void remapShuffle(std::vector<int>& order, int& pos, const std::vector<int>& oldToNew) {
    std::vector<int> next;
    int nextPos = 0;
    for (std::size_t i = 0; i < order.size(); ++i) {
        const int oldIdx = order[i];
        if (oldIdx < 0 || oldIdx >= static_cast<int>(oldToNew.size()) || oldToNew[oldIdx] < 0)
            continue;
        if (static_cast<int>(i) == pos)
            nextPos = static_cast<int>(next.size());
        next.push_back(oldToNew[oldIdx]);
    }
    order = std::move(next);
    pos = nextPos;
}

} // namespace audioqueue
