#pragma once
#include <nxui/core/DecodedImage.hpp>
#include <nxui/core/ImageDecode.hpp>
#include <new>

namespace nxui::image {
// Takes ownership of pixels, including on an injected or real copy failure.
// Copy is a seam so tests can exercise the actual production ownership path.
template<class Copy>
DecodedImage makeDecodedWithCopy(uint8_t* pixels, int w, int h, DecodeError error, Copy copy) {
    DecodedImage out;
    if (!pixels) {
        out.status = error == DecodeError::OutOfMemory ? DecodeStatus::OutOfMemory : DecodeStatus::NonPressureFailure;
        return out;
    }
    struct Owner { uint8_t* p; ~Owner() { stbi_image_free(p); } } owner{pixels};
    try { copy(out.rgba, pixels, static_cast<size_t>(w) * h * 4); }
    catch (const std::bad_alloc&) { out.status = DecodeStatus::OutOfMemory; return out; }
    out.width = w; out.height = h; out.status = DecodeStatus::Ok;
    return out;
}
inline DecodedImage makeDecoded(uint8_t* pixels, int w, int h, DecodeError error) {
    return makeDecodedWithCopy(pixels, w, h, error, [](auto& dst, const uint8_t* p, size_t n) { dst.assign(p, p + n); });
}
}
