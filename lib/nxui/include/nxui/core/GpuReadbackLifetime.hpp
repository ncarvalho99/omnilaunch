#pragma once
// Ownership policy for GPU memory that a one-shot readback submission may
// reference (staging buffer, temporary blit image). Free of deko3d and libnx so
// the exact production predicate and guard run in host tests.
//
//  * Before the submission was handed to the queue the GPU cannot reference the
//    memory: it is released normally.
//  * From the moment submitCommands() is called the memory may be referenced
//    until completion is PROVEN (GpuQuiesce.hpp: successful fence wait on a queue
//    that is still healthy). A local queue-error flag, a timeout or a failed wait
//    is never completion, so on any such path the memory is abandoned.
#include <utility>

namespace nxui {

enum class ReadbackDisposition { Release, Abandon };

inline ReadbackDisposition readbackDisposition(bool submitted, bool completionProven) {
    if (!submitted) return ReadbackDisposition::Release;
    return completionProven ? ReadbackDisposition::Release : ReadbackDisposition::Abandon;
}

// Declare AFTER the owning handles so it is destroyed BEFORE them: its
// destructor runs `abandon` (which must detach the handles without destroying
// them) when the policy says the memory may still be in use. Every return path
// of the enclosing function therefore follows the same policy.
template <class AbandonFn>
class ReadbackLifetimeGuard {
public:
    explicit ReadbackLifetimeGuard(AbandonFn fn) : m_abandon(std::move(fn)) {}
    ReadbackLifetimeGuard(const ReadbackLifetimeGuard&) = delete;
    ReadbackLifetimeGuard& operator=(const ReadbackLifetimeGuard&) = delete;
    ~ReadbackLifetimeGuard() {
        if (readbackDisposition(m_submitted, m_proven) == ReadbackDisposition::Abandon)
            m_abandon();
    }

    // Call immediately BEFORE the call that hands work to the queue, so a fault
    // raised from inside that call is already covered.
    void markSubmitted() { m_submitted = true; }
    // Call only with the result of a quiesce that proved completion.
    void markCompletionProven() { m_proven = true; }

    bool submitted() const { return m_submitted; }
    bool proven() const { return m_proven; }

private:
    AbandonFn m_abandon;
    bool m_submitted = false;
    bool m_proven = false;
};

} // namespace nxui
