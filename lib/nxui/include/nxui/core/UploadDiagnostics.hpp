#pragma once
// Bounded GPU upload diagnostics. Pure data + formatting so the host
// suite can exercise it; GpuDevice owns the instance and prints it only when a
// queue fault is first observed (no per-frame logging).
//
// Everything recorded here is something the menu already computes. Nothing is
// guessed: deko3d's release queue is opaque, so the hardware error code stays
// "unavailable" and these records exist to separate the credible hypotheses
// (near-full staging slot, layout/allocation mismatch, slot lifetime, in-flight
// overlap) in the next physical test.
#include <cstdint>
#include <cstdio>

namespace nxui {

struct UploadDiagRecord {
    uint32_t frame = 0;
    uint32_t width = 0, height = 0;
    uint32_t srcPitch = 0, dstPitch = 0;   // tightly packed vs 32-byte aligned
    uint32_t uploadBytes = 0;              // staging bytes written
    uint32_t stagingOffset = 0;            // offset inside the slot arena (0 when oversized)
    uint32_t stagingRemainingAfter = 0;    // arena bytes left after this copy
    uint32_t stagingSize = 0;              // arena capacity of the slot
    int32_t  slot = -1;
    uint32_t copiesInBatch = 0;            // copies recorded in the batch incl. this one
    uint8_t  oversized = 0;                // temporary block instead of arena
    uint8_t  reuploadLive = 0;
    uint8_t  slotWasInFlight = 0;          // slot fence had to be waited on before reuse
    uint8_t  otherSlotsInFlight = 0;       // bitmask of the other upload slots
};

struct ImageDiagRecord {
    uint32_t frame = 0;
    uint32_t width = 0, height = 0;
    uint32_t layoutBytes = 0;     // dk::ImageLayout::getSize()
    uint32_t layoutAlign = 0;     // dk::ImageLayout::getAlignment()
    uint32_t allocBytes = 0;      // block size actually requested (4 KiB rounded)
    uint64_t logicalBytes = 0;    // width * height * 4
};

template <class Rec, uint32_t N>
struct DiagRing {
    Rec rec[N] {};
    uint32_t next = 0;
    void push(const Rec& r) { rec[next % N] = r; ++next; }
    uint32_t count() const { return next < N ? next : N; }
    // i = 0 is the oldest retained record.
    const Rec& at(uint32_t i) const { return rec[(next - count() + i) % N]; }
};

inline constexpr uint32_t kDiagRingSize = 8;
// Only uploads at least this large are retained: icons and glyphs would flush
// the interesting records out of an 8-entry ring.
inline constexpr uint32_t kDiagMinUploadBytes = 1u * 1024u * 1024u;
// Capacity GpuDevice gives each diagnostic line (its `detail` buffer). The worst
// case of both formatters must fit; the host test enforces it.
inline constexpr size_t kDiagLineMax = 320;

struct UploadDiagnostics {
    DiagRing<UploadDiagRecord, kDiagRingSize> uploads;
    DiagRing<ImageDiagRecord, kDiagRingSize> images;
    ImageDiagRecord pendingImage {};   // geometry announced by Texture before its upload
    bool hasPendingImage = false;
    uint32_t largeUploadsSeen = 0;
};

// snprintf-style formatters. Return the number of characters that would have
// been written, as snprintf does; callers use a kDiagLineMax buffer.
inline int formatUploadDiag(char* buf, size_t n, const UploadDiagRecord& r) {
    return std::snprintf(buf, n,
        "[gpu-fault] recent_upload f=%u slot=%d %ux%u src_pitch=%u dst_pitch=%u bytes=%u "
        "off=%u remain=%u cap=%u copies=%u oversized=%u live=%u slot_was_in_flight=%u "
        "other_in_flight=0x%X",
        r.frame, r.slot, r.width, r.height, r.srcPitch, r.dstPitch, r.uploadBytes,
        r.stagingOffset, r.stagingRemainingAfter, r.stagingSize, r.copiesInBatch,
        r.oversized, r.reuploadLive, r.slotWasInFlight, r.otherSlotsInFlight);
}

inline int formatImageDiag(char* buf, size_t n, const ImageDiagRecord& r) {
    return std::snprintf(buf, n,
        "[gpu-fault] recent_image f=%u %ux%u logical=%llu layout=%u align=%u alloc=%u slack=%lld",
        r.frame, r.width, r.height, (unsigned long long)r.logicalBytes, r.layoutBytes,
        r.layoutAlign, r.allocBytes, (long long)r.allocBytes - (long long)r.layoutBytes);
}

} // namespace nxui
