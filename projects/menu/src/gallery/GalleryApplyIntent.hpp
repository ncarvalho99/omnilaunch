#pragma once
#include <cstdint>
#include <string>
#include <utility>

namespace gallery {
struct ApplyKey {
    std::uint64_t title;
    int category;
    std::uint64_t asset;
    std::string url;
    bool operator==(const ApplyKey&) const = default;
};
class ApplyIntent {
public:
    bool request(ApplyKey key) {
        if (m_pending || key.title == 0 || key.url.empty()) return false;
        m_key = std::move(key);
        m_pending = true;
        return true;
    }
    bool pending() const { return m_pending; }
    bool matches(const ApplyKey& key) const { return m_pending && m_key == key; }
    void cancelUnless(const ApplyKey& key) { if (!matches(key)) cancel(); }
    void cancel() { m_pending = false; }
    bool take(const ApplyKey& key) {
        if (!matches(key)) return false;
        cancel();
        return true;
    }
private:
    ApplyKey m_key{};
    bool m_pending = false;
};
}
