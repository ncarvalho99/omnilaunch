#pragma once
#include <cstdint>
#include <limits>

namespace nxui {
// Checked CPU staging layout in bytes. Compressed BC formats use rows of 4x4
// blocks, not rows of texels. `sourceBytes` describes tightly packed rows.
inline constexpr uint32_t kUploadBlockAlignment = 4096u;
struct UploadLayout {
    uint32_t sourcePitch = 0;
    uint32_t stagingPitch = 0;
    uint32_t rows = 0;
    uint32_t stagingBytes = 0;
};
inline bool makeUploadLayout(uint32_t width, uint32_t height, uint32_t blockWidth,
                             uint32_t blockHeight, uint32_t blockBytes,
                             uint64_t sourceBytes, UploadLayout& out) {
    out = {};
    if (!width || !height || !blockWidth || !blockHeight || !blockBytes ||
        width % blockWidth || height % blockHeight) return false;
    const uint64_t pitch = uint64_t(width / blockWidth) * blockBytes;
    const uint64_t rows = height / blockHeight;
    if (pitch > UINT32_MAX) return false;
    const uint64_t aligned = (pitch + 31u) & ~uint64_t(31u);
    if (aligned > UINT32_MAX) return false;
    // Oversized staging is rounded to DK_MEMBLOCK_ALIGNMENT (4096) before
    // allocation, so reject layouts for which that rounding would overflow.
    constexpr uint64_t kMaxAlignedBlock = uint64_t(UINT32_MAX) & ~uint64_t(kUploadBlockAlignment - 1u);
    if (aligned > kMaxAlignedBlock / rows || pitch > sourceBytes / rows) return false;
    const uint64_t bytes = aligned * rows;
    out = {static_cast<uint32_t>(pitch), static_cast<uint32_t>(aligned),
           static_cast<uint32_t>(rows), static_cast<uint32_t>(bytes)};
    return true;
}
}
