#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace themeshop::bannercache {

constexpr const char* kDir = "sdmc:/config/OmniLaunch/cache/banner-art";
constexpr std::uint64_t kMaxBytes = 48ull * 1024 * 1024;
constexpr std::uint64_t kMaxCandidateBytes = 6ull * 1024 * 1024;
using Key = std::pair<std::string, std::string>; // URL, revision token

// All operations perform filesystem I/O and must run off the render thread.
// One instance owns a directory; callers serialize across distinct instances.
// The validator must fully decode/validate the image, not merely check its magic.
class Cache {
public:
    using Validator = std::function<bool(const std::vector<std::uint8_t>&)>;
    using Commit = std::function<bool(const std::string&, const std::string&)>;
    explicit Cache(std::string directory = kDir, Validator validator = {},
                   Commit commit = {}, std::uint64_t nominalBytes = kMaxBytes,
                   std::uint64_t candidateBytes = kMaxCandidateBytes);
    bool load(const std::string& url, const std::string& token,
              std::vector<std::uint8_t>& out);
    // Validation is mandatory; a failed commit never removes the active slot.
    // Admission is recomputed for every store against the nominal budget. It
    // reclaims, in order: unpinned files and temporary writes, inactive
    // (superseded) slots, then the active slot of retirable keys, oldest first.
    // The active slot of a required key (and of the key being stored) is never
    // reclaimed. When required slots alone already exceed the budget, only a
    // same-or-smaller replacement of an existing required slot is admitted.
    bool store(const std::string& url, const std::string& token,
               const std::vector<std::uint8_t>& bytes);
    // Replace the whole pin set. `required` = current catalog and in-flight
    // candidate keys: never evicted. `retirable` = previous catalog and visible
    // keys: kept while there is room, evicted last under pressure. A key listed
    // in both is required. Omitting `retirable` pins everything as required.
    void protect(const std::vector<Key>& required, const std::vector<Key>& retirable = {});
    // Remove interrupted temporary writes, then reclaim to the nominal budget
    // with the same order as store(). Returns false on I/O error.
    bool cleanup();
    // Uses the same FNV-1a key as PreviewDiskCache, allowing caller-owned fallback.
    static std::string keyFor(const std::string& url, const std::string& token);
private:
    std::string directory_;
    Validator validator_;
    Commit commit_;
    std::uint64_t nominal_, candidate_;
    std::unordered_set<std::string> required_;
    std::unordered_set<std::string> retirable_;
    std::vector<std::string> rejected_;
    std::mutex mutex_;
};
}
