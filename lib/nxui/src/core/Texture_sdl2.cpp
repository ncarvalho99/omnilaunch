#include <nxui/core/Texture.hpp>
#include <nxui/core/GpuDevice.hpp>
#include <nxui/core/Renderer.hpp>
#include <SDL2/SDL.h>

#include <nxui/core/DecodedImageCopy.hpp>
#include <nxui/core/TextureSwap.hpp>
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#include <new>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <algorithm>
#include <vector>

namespace nxui {

Texture::~Texture() {
    if (m_sdlTex) {
        SDL_DestroyTexture(m_sdlTex);
        m_sdlTex = nullptr;
    }
}

Texture::Texture(Texture&& o) noexcept
    : m_sdlTex(o.m_sdlTex)
    , m_gpu(o.m_gpu)
    , m_width(o.m_width), m_height(o.m_height)
    , m_slot(o.m_slot), m_valid(o.m_valid)
    , m_lastStatus(o.m_lastStatus)
{
    o.m_sdlTex = nullptr;
    o.m_width = o.m_height = 0;
    o.m_slot = -1;
    o.m_valid = false;
    o.m_gpu = nullptr;
}

Texture& Texture::operator=(Texture&& o) noexcept {
    if (this != &o) {
        if (m_sdlTex) SDL_DestroyTexture(m_sdlTex);
        m_sdlTex = o.m_sdlTex;
        m_lastStatus = o.m_lastStatus;
        m_gpu    = o.m_gpu;
        m_width  = o.m_width;
        m_height = o.m_height;
        m_slot   = o.m_slot;
        m_valid  = o.m_valid;
        o.m_sdlTex = nullptr;
        o.m_width = o.m_height = 0;
        o.m_slot = -1;
        o.m_valid = false;
        o.m_gpu = nullptr;
    }
    return *this;
}

bool Texture::loadFromPixels(GpuDevice& gpu, Renderer& ren,
                             const uint8_t* rgba, int w, int h)
{
    // Transactional: no member (m_valid, m_width, m_height, m_gpu, m_slot, m_sdlTex) changes unless
    // the whole load succeeds. On any failure the previous texture, if any, stays live and usable.
    if (!rgba || w <= 0 || h <= 0) return false;
    SDL_Texture* current = m_sdlTex;
    const bool ok = swapTexture(current,
        [&]() -> SDL_Texture* {
            SDL_Texture* n = SDL_CreateTexture(gpu.sdlRenderer(),
                SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, w, h);
            if (!n) std::fprintf(stderr, "[Texture-SDL2] CreateTexture failed: %s\n", SDL_GetError());
            return n;
        },
        [&](SDL_Texture* n) {
            SDL_SetTextureBlendMode(n, SDL_BLENDMODE_BLEND);
            if (SDL_UpdateTexture(n, nullptr, rgba, w * 4) != 0) {
                std::fprintf(stderr, "[Texture-SDL2] UpdateTexture failed: %s\n", SDL_GetError());
                return false;
            }
            return true;
        },
        [](SDL_Texture* x) { SDL_DestroyTexture(x); });
    if (!ok) return false;
    m_sdlTex = current;
    m_gpu = &gpu;
    m_width = w;
    m_height = h;
    // Register in the renderer's slot table
    if (m_slot < 0) {
        m_slot = ren.gpu().slot(); // Will use the renderer's internal tracking
        // The SDL2 renderer tracks textures differently — slot is just an ID
    }
    m_valid = true;
    return true;
}

bool Texture::loadFromPixelsPooled(GpuDevice& gpu, Renderer& ren,
                                    const uint8_t* rgba, int w, int h)
{
    // SDL2 has no pool concept — just use the normal path
    return loadFromPixels(gpu, ren, rgba, w, h);
}

DecodedImage Texture::decodeFile(const std::string& path, int maxSide) {
    int w = 0, h = 0; image::DecodeError error;
    auto* pixels = image::decodeFileEx(path.c_str(), maxSide, w, h, error);
    return image::makeDecoded(pixels, w, h, error);
}
DecodedImage Texture::decodeMemory(const uint8_t* bytes, size_t size, int maxSide) {
    int w = 0, h = 0; image::DecodeError error;
    auto* pixels = image::decodeMemoryEx(bytes, size, maxSide, w, h, error);
    return image::makeDecoded(pixels, w, h, error);
}
bool Texture::loadFromDecoded(GpuDevice& gpu, Renderer& ren, const DecodedImage& image) {
    // SDL: an invalid image must not disturb a live texture (the deko backend keeps its baseline semantics).
    if (!image.valid()) return false;
    return loadFromPixels(gpu, ren, image.rgba.data(), image.width, image.height);
}
bool Texture::loadFromFile(GpuDevice& gpu, Renderer& ren, const std::string& path, int maxSide) {
    return loadFromDecoded(gpu, ren, decodeFile(path, maxSide));
}
bool Texture::loadFromMemory(GpuDevice& gpu, Renderer& ren, const uint8_t* data, size_t size, int maxSide) {
    return loadFromDecoded(gpu, ren, decodeMemory(data, size, maxSide));
}

bool Texture::loadFromSurface(GpuDevice& gpu, Renderer& ren,
                              const uint8_t* data, int w, int h, int pitch)
{
    if (pitch == w * 4) {
        return loadFromPixels(gpu, ren, data, w, h);
    }
    std::vector<uint8_t> tight(w * h * 4);
    for (int y = 0; y < h; ++y)
        std::memcpy(tight.data() + y * w * 4, data + y * pitch, w * 4);
    return loadFromPixels(gpu, ren, tight.data(), w, h);
}

bool Texture::updatePixels(GpuDevice& /*gpu*/, const void* pixels, uint32_t /*size*/) {
    if (!m_valid || !m_sdlTex || !pixels)
        return false;
    return SDL_UpdateTexture(m_sdlTex, nullptr, pixels, m_width * 4) == 0;
}

} // namespace nxui
