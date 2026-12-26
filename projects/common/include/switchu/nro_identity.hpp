#pragma once
// Identity of a homebrew .nro by its own header, not by comparing bytes.
//
// The loader is shipped as hbmenu.nro, so "is this file ours?" cannot be a byte
// comparison against a copy that may have been moved, replaced by a newer build
// or left behind as .prev/.tmp. The NRO/NACP header carries the application name
// the author chose, which is what the menu already uses to recognise its own
// loader (AppletLauncher::nroNamed). The daemon needs the same answer on the
// card, so the minimal parsing lives here: no libnx, no allocation beyond the
// NACP read, safe on a hostile or truncated file.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace switchu::nro {

// libnx layouts, spelled out so the host build does not need switch.h.
constexpr std::uint32_t kNroHeaderOffset = 0x10;   // after NroStart
// NroAssetHeader: magic(4), version(4), icon{u64 offset, u64 size},
// nacp{u64 offset, u64 size}, romfs{u64 offset, u64 size} - so the NACP
// section descriptor starts at 0x18, not 0x08 (that is the icon).
constexpr std::uint32_t kAssetNacpOffset = 0x18;
constexpr std::uint32_t kNacpLanguageSize = 0x300; // name[0x200] + author[0x100]
constexpr std::uint32_t kNacpLanguages = 16;
constexpr std::uint32_t kNacpNameSize = 0x200;
constexpr std::uint32_t kNacpMaxRead = 0x4000;

inline std::uint32_t readU32(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 0) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

inline std::uint64_t readU64(const std::uint8_t* p) {
    return static_cast<std::uint64_t>(readU32(p)) |
           (static_cast<std::uint64_t>(readU32(p + 4)) << 32);
}

// A NUL-terminated UTF-8 name field, clipped to the field.
inline std::string field(const char* text, std::size_t capacity) {
    std::size_t length = 0;
    while (length < capacity && text[length] != '\0') ++length;
    return std::string(text, length);
}

// True when the file is an NRO whose NACP name (any language) equals one of the
// given names, case-insensitively. False for a missing, truncated, non-NRO or
// name-less file: an unreadable header never proves ownership.
inline bool hasName(const std::string& path, const char* const* names, std::size_t count) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;

    std::uint8_t header[0x80];
    const bool headerOk = std::fseek(f, static_cast<long>(kNroHeaderOffset), SEEK_SET) == 0 &&
                          std::fread(header, 1, sizeof(header), f) == sizeof(header) &&
                          std::memcmp(header, "NRO0", 4) == 0;
    if (!headerOk) {
        std::fclose(f);
        return false;
    }
    const std::uint32_t nroSize = readU32(header + 8);
    if (nroSize < kNroHeaderOffset + sizeof(header) || nroSize > 0x10000000u) {
        std::fclose(f);
        return false;
    }

    std::uint8_t asset[40];
    const bool assetOk = std::fseek(f, static_cast<long>(nroSize), SEEK_SET) == 0 &&
                         std::fread(asset, 1, sizeof(asset), f) == sizeof(asset) &&
                         std::memcmp(asset, "ASET", 4) == 0;
    if (!assetOk) {
        std::fclose(f);
        return false;
    }
    const std::uint64_t nacpOffset = readU64(asset + kAssetNacpOffset);
    const std::uint64_t nacpSize = readU64(asset + kAssetNacpOffset + 8);
    if (nacpSize < kNacpLanguages * kNacpLanguageSize || nacpOffset > 0x10000000u ||
        nroSize + nacpOffset > 0x10000000u) {
        std::fclose(f);
        return false;
    }

    const std::size_t readSize = static_cast<std::size_t>(
        nacpSize < kNacpMaxRead ? nacpSize : kNacpMaxRead);
    std::uint8_t nacp[kNacpMaxRead];
    const bool nacpOk = std::fseek(f, static_cast<long>(nroSize + nacpOffset), SEEK_SET) == 0 &&
                        std::fread(nacp, 1, readSize, f) == readSize;
    std::fclose(f);
    if (!nacpOk) return false;

    for (std::uint32_t language = 0; language < kNacpLanguages; ++language) {
        const std::uint32_t base = language * kNacpLanguageSize;
        if (base + kNacpNameSize > readSize) break;
        if (nacp[base] == 0) continue;
        const std::string name = field(reinterpret_cast<const char*>(nacp) + base, kNacpNameSize);
        if (name.empty()) continue;
        for (std::size_t i = 0; i < count; ++i) {
            if (!names[i] || !*names[i]) continue;
            if (name.size() != std::strlen(names[i])) continue;
            bool same = true;
            for (std::size_t c = 0; c < name.size() && same; ++c) {
                const unsigned char a = static_cast<unsigned char>(name[c]);
                const unsigned char b = static_cast<unsigned char>(names[i][c]);
                const unsigned char la = (a >= 'A' && a <= 'Z') ? static_cast<unsigned char>(a + 32) : a;
                const unsigned char lb = (b >= 'A' && b <= 'Z') ? static_cast<unsigned char>(b + 32) : b;
                same = la == lb;
            }
            if (same) return true;
        }
    }
    return false;
}

// The OmniLaunch loader answers to both names: HomeNX is the upstream the
// product forked from and older cards still carry its build.
inline bool isProductLoader(const std::string& path) {
    static const char* const kNames[] = {"OmniLaunch-Loader", "HomeNX-Loader"};
    return hasName(path, kNames, sizeof(kNames) / sizeof(kNames[0]));
}

} // namespace switchu::nro
