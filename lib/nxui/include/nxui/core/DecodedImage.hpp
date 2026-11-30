#pragma once
#include <cstdint>
#include <cstddef>
#include <vector>

namespace nxui {
// NonPressureFailure includes unknown I/O and policy refusals; it is not proof of corruption.
enum class DecodeStatus { Ok, NonPressureFailure, OutOfMemory };

struct DecodedImage {
    std::vector<std::uint8_t> rgba;
    int width  = 0;
    int height = 0;
    DecodeStatus status = DecodeStatus::NonPressureFailure;

    bool valid() const {
        return width > 0 && height > 0
            && rgba.size() >= static_cast<std::size_t>(width) * height * 4;
    }
};

}
