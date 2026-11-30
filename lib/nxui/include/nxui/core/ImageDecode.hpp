#pragma once
// Picture decoding shared by Texture and the menu's artwork workers.
//
// Adapted from HomeNX (ad3333m/homenx, GPL-3.0) commit 8a86099,
// lib/nxui/include/nxui/core/ImageDecode.hpp, by frcjules.
//
// stb_image decodes at full size before anything can be scaled down: a 4K
// picture is 33 MB of RGBA at once in the heap, whatever size it is shown at.
// So the size is read from the header first:
// - over kMaxPixels (3840x2160) it is refused with a log line. Theme
//   backgrounds, phone-size lock pictures and 3840x1240 SteamGridDB heroes
//   stay under it.
// - from kBigPixels (2 MiP) on, one such decode runs at a time (BigDecode),
//   so two big pictures never sit in the heap together.
//
// WHAT BOUNDS A DECODE (and what does not). Before any pixel buffer is allocated:
//   1. the file is read ONCE into a buffer capped at kMaxFileBytes (64 MiB; larger is a policy
//      refusal, not corruption). The probe and the decode then run on those same immutable bytes, so
//      a file replaced on disk between "probe" and "load" cannot change what is decoded (no TOCTOU);
//   2. the header probe (stbi_info_from_memory) yields the dimensions, and an area over kMaxPixels is
//      refused before the decoder allocates its output;
//   3. decodes of >= kBigPixels, and file reads of >= kBigFileBytes, are serialized (BigDecode), so
//      large buffers never coexist.
// The width/height/area test after the decode is only a defensive net; it is NOT the bound.
// Residual peak memory that these do NOT bound: stb's working set is a multiple of the output, e.g.
// progressive JPEG coefficient buffers (several bytes per pixel per component), PNG filter/inflate
// buffers (about one extra raw scanline buffer plus the 16-bit intermediate for 16-bit PNGs), and the
// 16->8 bit conversion copy. A 3840x2160 decode can therefore momentarily need several times its
// 33 MB RGBA output, plus the input buffer. maxSide shrinks the RESULT, not that peak.
//
// Include this before defining STB_IMAGE_IMPLEMENTATION in a file that does.
#include <nxui/third_party/stb/stb_image.h>

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#ifdef NXUI_IMAGE_ALLOC_FAULT_INJECTION
#include <set>
#endif

namespace nxui::image {

// ---- Allocation accounting for stb_image ---------------------------------
// stbi_failure_reason() cannot tell "the heap said no" from "bad data": it is
// thread-local state that is never cleared, a malloc failure inside a probe
// (stbi_info*) is overwritten by the next format's "unknown image type", and the
// size-overflow guard reports "outofmem" for a corrupt header. So the allocator
// itself is hooked: every refused request bumps a per-thread counter, and a
// decode is OutOfMemory exactly when the counter moved during the failed call.
// STBI_MALLOC/REALLOC/FREE take effect in any translation unit that includes
// this header BEFORE it defines STB_IMAGE_IMPLEMENTATION (Texture.cpp does).
inline unsigned& allocRefusals() {
    static thread_local unsigned n = 0;
    return n;
}
#ifdef NXUI_IMAGE_ALLOC_FAULT_INJECTION
// Host tests only: fail the (countdown+1)-th allocation of this thread. -1 = off.
inline long long& allocFailCountdown() {
    static thread_local long long n = -1;
    return n;
}
inline bool injectAllocFailure() {
    long long& c = allocFailCountdown();
    if (c < 0) return false;
    if (c == 0) { c = -1; return true; }
    --c;
    return false;
}
#else
inline bool injectAllocFailure() { return false; }
#endif
#ifdef NXUI_IMAGE_ALLOC_FAULT_INJECTION
// Host tests only: the largest single allocation REQUESTED (counted before an injected refusal) by
// stb or by the file-read buffer on this thread. Lets a test prove that a refused header never led
// to a large allocation. Reset it by assigning 0.
inline std::size_t& maxAllocRequest() {
    static thread_local std::size_t m = 0;
    return m;
}
inline void noteAllocRequest(std::size_t n) { if (n > maxAllocRequest()) maxAllocRequest() = n; }
// Host tests only: the set of blocks stb allocated and has not freed. Exact for stbMalloc/stbRealloc
// blocks released through stbFree/stbi_image_free (pointer tracking, so a realloc that moves a block is
// handled). Limits: the std::set itself allocates through operator new (it can throw under real memory
// exhaustion, and is not itself fault-injected); a tracked block released with a bare std::free stays in
// the set and shows as a false leak; blocks not allocated through the hooks (the file-read buffer) are
// not tracked here and rely on a sanitizer to prove release.
inline std::set<void*>& liveSet() {
    static thread_local std::set<void*> s;
    return s;
}
inline long long liveAllocs() { return static_cast<long long>(liveSet().size()); }
#endif
#ifndef NXUI_IMAGE_ALLOC_FAULT_INJECTION
inline void noteAllocRequest(std::size_t) {}
#endif
inline void* stbMalloc(std::size_t n) {
    noteAllocRequest(n);
    void* p = injectAllocFailure() ? nullptr : std::malloc(n);
    if (!p && n) ++allocRefusals();
#ifdef NXUI_IMAGE_ALLOC_FAULT_INJECTION
    if (p) liveSet().insert(p);
#endif
    return p;
}
inline void* stbRealloc(void* old, std::size_t n) {
    noteAllocRequest(n);
    void* p = injectAllocFailure() ? nullptr : std::realloc(old, n);
    if (!p && n) ++allocRefusals();   // on failure the old block is still owned by stb, which frees it
#ifdef NXUI_IMAGE_ALLOC_FAULT_INJECTION
    if (p) { if (old) liveSet().erase(old); liveSet().insert(p); }   // success: the old block is gone
#endif
    return p;
}
inline void stbFree(void* p) {
#ifdef NXUI_IMAGE_ALLOC_FAULT_INJECTION
    if (p) liveSet().erase(p);
#endif
    std::free(p);
}

constexpr long long kMaxPixels = 3840LL * 2160;
constexpr long long kBigPixels = 2LL * 1024 * 1024;
constexpr long long kMaxFileBytes = 64LL * 1024 * 1024;   // larger files are a policy refusal
constexpr long long kBigFileBytes = 4LL * 1024 * 1024;    // reads from here on are serialized
#ifdef NXUI_IMAGE_ALLOC_FAULT_INJECTION
inline long long& fileByteCapOverride() { static long long v = -1; return v; }   // tests only (single thread)
inline long long fileByteCap() { return fileByteCapOverride() >= 0 ? fileByteCapOverride() : kMaxFileBytes; }
// Tests only: called after the single file read, before the bytes are decoded. A test uses it to
// replace the file on disk and prove the decode still uses the bytes already read.
using FileReadHook = void (*)(const char* path);
inline FileReadHook& afterFileReadHook() { static thread_local FileReadHook h = nullptr; return h; }
#else
inline long long fileByteCap() { return kMaxFileBytes; }
#endif

// Held around a decode of w x h: waits while another big one runs.
class BigDecode {
public:
    BigDecode(int w, int h) : BigDecode(static_cast<long long>(w) * h >= kBigPixels) {}
    // The gate is not recursive: a caller that already holds it passes false to nested decodes.
    explicit BigDecode(bool big) : m_big(big) {
        if (!m_big) return;
        std::unique_lock<std::mutex> lk(mutex());
        cv().wait(lk, [] { return !running(); });
        running() = true;
    }
    ~BigDecode() {
        if (!m_big) return;
        {
            std::lock_guard<std::mutex> lk(mutex());
            running() = false;
        }
        cv().notify_one();
    }
    BigDecode(const BigDecode&) = delete;
    BigDecode& operator=(const BigDecode&) = delete;

private:
    static std::mutex& mutex() { static std::mutex m; return m; }
    static std::condition_variable& cv() { static std::condition_variable c; return c; }
    static bool& running() { static bool r = false; return r; }
    bool m_big;
};

// False (with a log line) for a size that can't or shouldn't be decoded.
inline bool sizeAllowed(int w, int h, const char* what) {
    if (w <= 0 || h <= 0) {
        std::printf("[Texture] decoded %dx%d, refusing: %s\n", w, h, what ? what : "?");
        return false;
    }
    if (static_cast<long long>(w) * h > kMaxPixels) {
        std::printf("[Texture] %dx%d is over %lld pixels, refusing: %s\n", w, h, kMaxPixels, what ? what : "?");
        return false;
    }
    return true;
}

// Nearest-neighbour shrink to fit maxSide (0: keep). Takes the stbi buffer and
// returns a malloc'd one (std::free either way); w and h follow.
inline uint8_t* fitSide(uint8_t* data, int& w, int& h, int maxSide) {
    if (!data || maxSide <= 0 || (w <= maxSide && h <= maxSide)) return data;
    const float scale = std::min((float)maxSide / w, (float)maxSide / h);
    const int dw = std::max(1, (int)(w * scale));
    const int dh = std::max(1, (int)(h * scale));
    uint8_t* scaled = (uint8_t*)stbMalloc((size_t)dw * dh * 4);
    if (!scaled) { stbi_image_free(data); w = h = 0; return nullptr; }
    // Use size_t arithmetic throughout: y*h, x*w and row offsets all overflow signed int for
    // wide/tall images (e.g. 3840-wide at full scale before shrink). dw/dh fit in int after scale.
    for (size_t y = 0; y < (size_t)dh; ++y) {
        const size_t sy = y * (size_t)h / (size_t)dh;
        for (size_t x = 0; x < (size_t)dw; ++x) {
            const size_t sx = x * (size_t)w / (size_t)dw;
            std::memcpy(scaled + (y * (size_t)dw + x) * 4, data + (sy * (size_t)w + sx) * 4, 4);
        }
    }
    stbi_image_free(data);
    w = dw;
    h = dh;
    return scaled;
}

// Why a decode returned nullptr. OutOfMemory means the data may well be fine and
// the heap was the problem (retry later, keep the bytes). BadData is a
// non-pressure failure, NOT proof of corruption: it includes IO and policy
// refusal. Only a confirmed allocation refusal is OutOfMemory.
enum class DecodeError { None, BadData, OutOfMemory };

// Decode bytes already in memory. alreadyGated: the caller holds the BigDecode gate (it is not
// recursive), so a large file read plus its decode use ONE gate acquisition. Both the probe and the
// load see the same immutable bytes.
inline uint8_t* decodeMemoryImpl(const uint8_t* bytes, size_t size, int maxSide, int& w, int& h,
                                 DecodeError& err, bool alreadyGated, const char* what) {
    err = DecodeError::BadData;
    int ch = 0;
    w = h = 0;
    if (!bytes || size == 0 || size > 0x7FFFFFFF) return nullptr;
    const unsigned before = allocRefusals();
    const bool probed = stbi_info_from_memory(bytes, (int)size, &w, &h, &ch) != 0;
    // A refusal during the probe makes its answer untrustworthy: stbi_info tries every format in turn
    // and the JPEG and GIF probes allocate BEFORE checking their signature, so a refused request can
    // fail a probe that would otherwise have matched, or be hit by input that is not that format at all.
    // Treating this as OutOfMemory is deliberately conservative: it means "a request was refused", not
    // "these bytes would decode". The consumers retry behind a RetryGate, so wrongly deferring a
    // genuinely bad file costs one bounded retry per cooldown, never a permanent loss and never a storm.
    if (allocRefusals() != before) { err = DecodeError::OutOfMemory; w = h = 0; return nullptr; }   // no stdio on this path
    if (!probed) { w = h = 0; return nullptr; }
    if (!sizeAllowed(w, h, what)) { w = h = 0; return nullptr; }   // area cap: BEFORE the output is allocated
    BigDecode gate(!alreadyGated && static_cast<long long>(w) * h >= kBigPixels);
    const unsigned beforeLoad = allocRefusals();
    uint8_t* data = stbi_load_from_memory(bytes, (int)size, &w, &h, &ch, 4);
    if (!data) {
        err = allocRefusals() != beforeLoad ? DecodeError::OutOfMemory : DecodeError::BadData;
        w = h = 0;
        return nullptr;
    }
    // Defensive net ONLY, not the bound (the bound is the probe above, on identical bytes). The
    // decoder cannot disagree with its own probe for the same input; this guards a future change.
    if (w <= 0 || h <= 0 || static_cast<long long>(w) * h > kMaxPixels) {
        stbi_image_free(data);
        w = h = 0;
        return nullptr;
    }
    data = fitSide(data, w, h, maxSide);
    err = data ? DecodeError::None : DecodeError::OutOfMemory;
    return data;
}

// Like decodeMemory, but says why it failed. A refused shrink frees the decoded
// buffer and reports OutOfMemory; a positive maxSide bounds the RESULT.
inline uint8_t* decodeMemoryEx(const uint8_t* bytes, size_t size, int maxSide,
                               int& w, int& h, DecodeError& err) {
    return decodeMemoryImpl(bytes, size, maxSide, w, h, err, false, "(in memory)");
}

inline uint8_t* decodeMemory(const uint8_t* bytes, size_t size, int maxSide, int& w, int& h) {
    DecodeError err = DecodeError::None;
    return decodeMemoryEx(bytes, size, maxSide, w, h, err);
}

// RGBA8 at most maxSide per side, or nullptr (err says why). Free with std::free.
// The file is opened and read ONCE (bounded by fileByteCap()); probe and decode then run on that same
// buffer. An I/O failure, an empty or oversized file are BadData (non-pressure): not proof of corruption.
// Only a refused allocation (the read buffer or anything inside stb) is OutOfMemory.
inline uint8_t* decodeFileEx(const char* path, int maxSide, int& w, int& h, DecodeError& err) {
    err = DecodeError::BadData;
    w = h = 0;
    if (!path) return nullptr;
    std::FILE* f = std::fopen(path, "rb");
    if (!f) { std::printf("[Texture] cannot open: %s\n", path); return nullptr; }
    long long fsize = -1;
    if (std::fseek(f, 0, SEEK_END) == 0) {
        const long e = std::ftell(f);
        if (e >= 0 && std::fseek(f, 0, SEEK_SET) == 0) fsize = e;
    }
    if (fsize <= 0) {
        std::fclose(f);
        std::printf("[Texture] empty or unreadable size: %s\n", path);
        return nullptr;
    }
    if (fsize > fileByteCap()) {
        std::fclose(f);
        std::printf("[Texture] file over %lld bytes, refusing: %s\n", fileByteCap(), path);
        return nullptr;   // policy refusal
    }
    const bool bigFile = fsize >= kBigFileBytes;
    BigDecode gate(bigFile);   // bounds concurrent large buffers; held through the decode
    noteAllocRequest(static_cast<std::size_t>(fsize));
    std::unique_ptr<uint8_t[]> buf(injectAllocFailure() ? nullptr
                                                        : new (std::nothrow) uint8_t[static_cast<std::size_t>(fsize)]);
    if (!buf) {
        ++allocRefusals();
        std::fclose(f);
        err = DecodeError::OutOfMemory;   // no stdio on this path
        return nullptr;
    }
    const std::size_t got = std::fread(buf.get(), 1, static_cast<std::size_t>(fsize), f);
    std::fclose(f);
    if (got != static_cast<std::size_t>(fsize)) {
        std::printf("[Texture] short read: %s\n", path);
        return nullptr;   // I/O problem, not proof of corruption
    }
#ifdef NXUI_IMAGE_ALLOC_FAULT_INJECTION
    if (afterFileReadHook()) afterFileReadHook()(path);
#endif
    uint8_t* out = decodeMemoryImpl(buf.get(), got, maxSide, w, h, err, bigFile, path);
    if (!out && err == DecodeError::BadData) std::printf("[Texture] decode FAILED: %s\n", path);
    return out;
}

inline uint8_t* decodeFile(const char* path, int maxSide, int& w, int& h) {
    DecodeError err = DecodeError::None;
    return decodeFileEx(path, maxSide, w, h, err);
}

} // namespace nxui::image

// Route stb_image's allocations through the counting hooks. Defined after the
// declarations above; they only take effect where STB_IMAGE_IMPLEMENTATION is
// defined afterwards (see the note at the top of this file).
#ifndef STBI_MALLOC
#define STBI_MALLOC(sz)        ::nxui::image::stbMalloc(sz)
#define STBI_REALLOC(p, newsz) ::nxui::image::stbRealloc((p), (newsz))
#define STBI_FREE(p)           ::nxui::image::stbFree(p)
#endif
