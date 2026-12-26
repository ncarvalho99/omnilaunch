#pragma once
// Small self-contained SHA-256 (FIPS 180-4).
//
// The daemon, the menu and the host tests all need to prove that a file on the
// card is the exact product file before they are allowed to remove or replace
// it. mbedtls is only linked into the menu, libnx has no hash API for this, and
// the host suites compile these headers without a console toolchain, so the
// digest lives here: no allocation, no platform calls, one implementation that
// every consumer shares.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace switchu::sha256 {

struct Context {
    std::uint32_t h[8];
    std::uint64_t bits;
    std::uint8_t block[64];
    std::size_t used;
};

inline std::uint32_t rotr(std::uint32_t value, int count) {
    return (value >> count) | (value << (32 - count));
}

inline void compress(Context& ctx, const std::uint8_t* p) {
    static constexpr std::uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
    };
    std::uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = (static_cast<std::uint32_t>(p[i * 4]) << 24) |
               (static_cast<std::uint32_t>(p[i * 4 + 1]) << 16) |
               (static_cast<std::uint32_t>(p[i * 4 + 2]) << 8) |
               static_cast<std::uint32_t>(p[i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i) {
        const std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    std::uint32_t a = ctx.h[0], b = ctx.h[1], c = ctx.h[2], d = ctx.h[3];
    std::uint32_t e = ctx.h[4], f = ctx.h[5], g = ctx.h[6], h = ctx.h[7];
    for (int i = 0; i < 64; ++i) {
        const std::uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        const std::uint32_t ch = (e & f) ^ (~e & g);
        const std::uint32_t t1 = h + s1 + ch + k[i] + w[i];
        const std::uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const std::uint32_t t2 = s0 + maj;
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    ctx.h[0] += a; ctx.h[1] += b; ctx.h[2] += c; ctx.h[3] += d;
    ctx.h[4] += e; ctx.h[5] += f; ctx.h[6] += g; ctx.h[7] += h;
}

inline void reset(Context& ctx) {
    static constexpr std::uint32_t iv[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                                            0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    std::memcpy(ctx.h, iv, sizeof(iv));
    ctx.bits = 0;
    ctx.used = 0;
}

inline void update(Context& ctx, const void* data, std::size_t size) {
    const std::uint8_t* bytes = static_cast<const std::uint8_t*>(data);
    std::size_t left = size;
    ctx.bits += static_cast<std::uint64_t>(size) * 8u;
    while (left > 0) {
        const std::size_t take = (left < sizeof(ctx.block) - ctx.used) ? left : sizeof(ctx.block) - ctx.used;
        std::memcpy(ctx.block + ctx.used, bytes, take);
        ctx.used += take;
        bytes += take;
        left -= take;
        if (ctx.used == sizeof(ctx.block)) {
            compress(ctx, ctx.block);
            ctx.used = 0;
        }
    }
}

inline void finish(Context& ctx, std::uint8_t out[32]) {
    const std::uint64_t bits = ctx.bits;
    std::uint8_t pad = 0x80;
    update(ctx, &pad, 1);
    std::uint8_t zero = 0;
    while (ctx.used != 56) update(ctx, &zero, 1);
    std::uint8_t length[8];
    for (int i = 0; i < 8; ++i) length[i] = static_cast<std::uint8_t>((bits >> (56 - i * 8)) & 0xffu);
    update(ctx, length, sizeof(length));
    for (int i = 0; i < 8; ++i) {
        out[i * 4] = static_cast<std::uint8_t>(ctx.h[i] >> 24);
        out[i * 4 + 1] = static_cast<std::uint8_t>(ctx.h[i] >> 16);
        out[i * 4 + 2] = static_cast<std::uint8_t>(ctx.h[i] >> 8);
        out[i * 4 + 3] = static_cast<std::uint8_t>(ctx.h[i]);
    }
}

inline std::string hex(const std::uint8_t digest[32]) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (int i = 0; i < 32; ++i) {
        out.push_back(kDigits[digest[i] >> 4]);
        out.push_back(kDigits[digest[i] & 0x0fu]);
    }
    return out;
}

// Reads the whole file. False when it does not exist, cannot be opened or the
// read fails; callers treat that as "not this product file" and keep the file.
inline bool fileDigest(const std::string& path, std::string* hexOut, std::uint64_t* sizeOut) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    Context ctx;
    reset(ctx);
    std::uint8_t buffer[64 * 1024];
    std::uint64_t total = 0;
    bool ok = true;
    for (;;) {
        const std::size_t n = std::fread(buffer, 1, sizeof(buffer), f);
        if (n == 0) break;
        update(ctx, buffer, n);
        total += n;
    }
    if (std::ferror(f) != 0) ok = false;
    std::fclose(f);
    if (!ok) return false;
    std::uint8_t digest[32];
    finish(ctx, digest);
    if (hexOut) *hexOut = hex(digest);
    if (sizeOut) *sizeOut = total;
    return true;
}

inline std::string dataHex(const void* data, std::size_t size) {
    Context ctx;
    reset(ctx);
    update(ctx, data, size);
    std::uint8_t digest[32];
    finish(ctx, digest);
    return hex(digest);
}

} // namespace switchu::sha256
