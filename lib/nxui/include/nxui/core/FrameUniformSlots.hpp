#pragma once
// Slots for uniform blocks the CPU writes while a frame is being recorded.
//
// A CPU write is not ordered with the draws already recorded in the same frame,
// so a slot is handed out once per frame and is never reused before the owner
// calls beginFrame() for that frame slot, which it may only do after the GPU
// finished the frame that used it. There is no wraparound.
//
// The first BaseSlots come from memory the owner already has. A frame that needs
// more gets extra chunks, which are kept for later frames. When a chunk cannot be
// made take() returns false and the caller must not draw with that block.
//
// Header-only and backend-neutral so host tests exercise the shipped rules.

#include <cstdint>
#include <utility>

namespace nxui {

// Chunk: default-constructible, movable, explicitly convertible to bool.
template <int Frames, uint32_t BaseSlots, uint32_t ChunkSlots, uint32_t MaxChunks, class Chunk>
class FrameUniformSlots {
public:
    struct Slot {
        Chunk*   chunk = nullptr; // null: the owner's base memory
        uint32_t index = 0;       // within the chunk or the base memory
    };

    // Only after the GPU finished the previous frame recorded in this slot.
    void beginFrame(int frame) {
        m_used[frame] = 0;
        m_refused[frame] = false;
    }

    // make() -> Chunk, empty on failure. A failure is not retried until the next
    // frame, so a low-memory frame does not attempt one allocation per draw.
    template <class Make>
    bool take(int frame, Make&& make, Slot& out) {
        const uint32_t n = m_used[frame];
        if (n < BaseSlots) {
            out = {nullptr, n};
            m_used[frame] = n + 1u;
            return true;
        }
        const uint32_t extra = n - BaseSlots;
        const uint32_t which = extra / ChunkSlots;
        if (which >= MaxChunks || m_refused[frame])
            return false;
        Chunk& chunk = m_chunks[frame][which];
        if (!static_cast<bool>(chunk)) {
            chunk = make();
            if (!static_cast<bool>(chunk)) {
                m_refused[frame] = true;
                return false;
            }
        }
        out = {&chunk, extra % ChunkSlots};
        m_used[frame] = n + 1u;
        return true;
    }

    uint32_t used(int frame) const { return m_used[frame]; }

    // Teardown only, once no frame is in flight.
    void release() {
        for (int f = 0; f < Frames; ++f) {
            for (Chunk& chunk : m_chunks[f])
                chunk = Chunk{};
            beginFrame(f);
        }
    }

private:
    uint32_t m_used[Frames] {};
    bool     m_refused[Frames] {};
    Chunk    m_chunks[Frames][MaxChunks] {};
};

} // namespace nxui
