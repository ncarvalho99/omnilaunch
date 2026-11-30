#pragma once
// Does an image file have the structure of a COMPLETE file of its format?
//
// stbi_info reads only the header, so a download cut short keeps a valid IHDR /
// SOF and passes it (truncation gap). This walks the container's own framing, with
// bounded work, no pixel decoding and no heap allocation (an 8 KiB stack window).
// It answers "is the primary image's data all there", NOT "will it decode": a
// flipped bit inside a complete file still fails later, in the decoder.
//
// JPEG: marker segments are skipped by their declared length, so an EOI (FF D9)
// that lives INSIDE an APPn segment (an embedded thumbnail, EXIF, MPF) is never
// mistaken for the end of the primary image. After SOS the entropy-coded data is
// scanned for the next real marker (FF 00 stuffing and FF D0..D7 restart markers
// are data), which also covers progressive files (several SOS) and multi-scan
// baseline. Complete means: SOI, at least one SOF, at least one scan, then a
// top-level EOI. Bytes after that EOI (trailers, motion-photo appendices,
// padding) are ignored.
// PNG: signature, then chunks by length. IHDR must come first (or after CgBI) with length 13, at
// least one IDAT must precede IEND, and IEND (length 0) must be fully present.
// Bytes inside chunk payloads are never interpreted, so a payload containing the
// text "IEND" proves nothing.
//
// Four outcomes, because the callers differ in what they may do on doubt:
//  Complete   the structure ends properly.
//  Truncated  the file ends before the structure does.
//  Malformed  a length or ordering rule is violated.
//  Unknown    the check could not finish (I/O error, file above kMaxFileBytes,
//             work budget exhausted). NOT evidence of damage.
// Artwork that may be a user's manual choice is only discarded on Truncated or
// Malformed (accepts()); Unknown keeps it.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace steamgriddb::completeness {

enum class Container { Png, Jpeg, Other };
enum class Completeness { Complete, Truncated, Malformed, Unknown };

constexpr bool accepts(Completeness c) { return c == Completeness::Complete || c == Completeness::Unknown; }
inline const char* name(Completeness c) {
    switch (c) {
    case Completeness::Complete: return "complete";
    case Completeness::Truncated: return "truncated";
    case Completeness::Malformed: return "malformed";
    case Completeness::Unknown: return "unknown";
    }
    return "?";
}

// Work bounds. A larger file is not examined (Unknown), so the walk is O(<= 32 MiB).
constexpr std::uint64_t kMaxFileBytes = 32ull * 1024 * 1024;
constexpr std::uint32_t kMaxSegments = 1u << 20;   // markers / chunks visited
constexpr std::size_t kWindow = 8 * 1024;   // lives on the caller's stack: keep it small

inline Container sniff(const unsigned char* head, std::size_t n) {
    static const unsigned char kPng[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    if (n >= 8 && std::memcmp(head, kPng, 8) == 0) return Container::Png;
    if (n >= 3 && head[0] == 0xFF && head[1] == 0xD8 && head[2] == 0xFF) return Container::Jpeg;
    return Container::Other;
}

// Byte sources. read() returns false on any short read or error.
struct MemSource {
    const unsigned char* p;
    std::size_t n;
    bool read(std::uint64_t off, unsigned char* dst, std::size_t len) const {
        if (off > n || len > n - off) return false;
        std::memcpy(dst, p + off, len);
        return true;
    }
};
struct FileSource {
    std::FILE* f;
    bool read(std::uint64_t off, unsigned char* dst, std::size_t len) const {
        if (!f || off > kMaxFileBytes) return false;
        if (std::fseek(f, static_cast<long>(off), SEEK_SET) != 0) return false;
        return std::fread(dst, 1, len, f) == len;
    }
};

// A sliding window over a source of known size.
template <class Source>
class Window {
public:
    Window(const Source& s, std::uint64_t size) : m_s(s), m_size(size) {}
    std::uint64_t size() const { return m_size; }
    bool ioError() const { return m_ioError; }
    // Byte at off, or -1 at/after the end, or -2 on an I/O error.
    int at(std::uint64_t off) {
        if (off >= m_size) return -1;
        if (!cover(off)) return -2;
        return m_buf[off - m_base];
    }
    // Contiguous bytes starting at off (>= 1 unless off is at the end or I/O failed).
    const unsigned char* span(std::uint64_t off, std::size_t& avail) {
        avail = 0;
        if (off >= m_size || !cover(off)) return nullptr;
        avail = static_cast<std::size_t>(m_base + m_len - off);
        return m_buf + (off - m_base);
    }
private:
    bool cover(std::uint64_t off) {
        if (m_len != 0 && off >= m_base && off < m_base + m_len) return true;
        const std::uint64_t left = m_size - off;
        const std::size_t want = left < kWindow ? static_cast<std::size_t>(left) : kWindow;
        if (!m_s.read(off, m_buf, want)) { m_ioError = true; m_len = 0; return false; }
        m_base = off;
        m_len = want;
        return true;
    }
    const Source& m_s;
    std::uint64_t m_size;
    unsigned char m_buf[kWindow];
    std::uint64_t m_base = 0;
    std::size_t m_len = 0;
    bool m_ioError = false;
};

template <class Source>
Completeness jpegStructure(const Source& src, std::uint64_t size) {
    if (size > kMaxFileBytes) return Completeness::Unknown;
    Window<Source> w(src, size);
    if (w.at(0) != 0xFF || w.at(1) != 0xD8) return w.ioError() ? Completeness::Unknown : Completeness::Malformed;
    std::uint64_t pos = 2;
    bool sawSof = false, sawScan = false;
    for (std::uint32_t visited = 0; visited < kMaxSegments; ++visited) {
        // Next marker: padding or junk before an FF is skipped (stb_image does the same).
        int b = w.at(pos);
        while (b >= 0 && b != 0xFF) b = w.at(++pos);
        if (b == -2) return Completeness::Unknown;
        if (b == -1) return Completeness::Truncated;     // the file ended before an EOI
        while (b == 0xFF) b = w.at(++pos);               // fill bytes
        if (b == -2) return Completeness::Unknown;
        if (b == -1) return Completeness::Truncated;
        const int m = b;
        ++pos;
        // A second top-level SOI before the primary EOI is not JPEG: without this a file cut inside its
        // scan followed by a different JPEG would borrow that file's EOI. (Thumbnails live INSIDE APPn
        // segments, which are skipped by length; secondary pictures come after the primary EOI.)
        if (m == 0xD8) return Completeness::Malformed;
        if (m == 0x00 || m == 0x01 || (m >= 0xD0 && m <= 0xD7)) continue;   // no length
        if (m == 0xD9) {
            if (!sawSof || !sawScan) return Completeness::Malformed;   // EOI with no image data
            return Completeness::Complete;
        }
        const int hi = w.at(pos), lo = w.at(pos + 1);
        if (hi == -2 || lo == -2) return Completeness::Unknown;
        if (hi < 0 || lo < 0) return Completeness::Truncated;
        const unsigned len = static_cast<unsigned>(hi) << 8 | static_cast<unsigned>(lo);
        if (len < 2) return Completeness::Malformed;
        const std::uint64_t segEnd = pos + len;
        if (segEnd > size) return Completeness::Truncated;     // this segment is cut short
        pos = segEnd;
        if ((m >= 0xC0 && m <= 0xCF) && m != 0xC4 && m != 0xC8 && m != 0xCC) sawSof = true;
        if (m == 0xDA) {
            sawScan = true;
            // Entropy-coded data: every FF is followed by 00 (stuffing), D0..D7
            // (restart) or a real marker. Find the next real marker.
            for (;;) {
                std::size_t avail = 0;
                const unsigned char* p = w.span(pos, avail);
                if (!p) return w.ioError() ? Completeness::Unknown : Completeness::Truncated;
                const void* ff = std::memchr(p, 0xFF, avail);
                if (!ff) { pos += avail; continue; }
                const std::uint64_t ffPos = pos + static_cast<std::uint64_t>(static_cast<const unsigned char*>(ff) - p);
                std::uint64_t q = ffPos + 1;
                int c = w.at(q);
                while (c == 0xFF) c = w.at(++q);
                if (c == -2) return Completeness::Unknown;
                if (c == -1) return Completeness::Truncated;
                if (c == 0x00 || (c >= 0xD0 && c <= 0xD7)) { pos = q + 1; continue; }
                pos = ffPos;      // a real marker: the main loop reads it
                break;
            }
        }
    }
    return Completeness::Unknown;   // work budget
}

template <class Source>
Completeness pngStructure(const Source& src, std::uint64_t size) {
    if (size > kMaxFileBytes) return Completeness::Unknown;
    Window<Source> w(src, size);
    static const unsigned char kSig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    for (int i = 0; i < 8; ++i) {
        const int b = w.at(i);
        if (b == -2) return Completeness::Unknown;
        if (b < 0) return Completeness::Truncated;
        if (b != kSig[i]) return Completeness::Malformed;
    }
    std::uint64_t pos = 8;
    bool sawIhdr = false, sawIdat = false, sawCgbi = false;
    auto u8 = [&](std::uint64_t o) { return w.at(o); };
    for (std::uint32_t visited = 0; visited < kMaxSegments; ++visited) {
        unsigned char hdr[8];
        for (int i = 0; i < 8; ++i) {
            const int b = u8(pos + i);
            if (b == -2) return Completeness::Unknown;
            if (b < 0) return Completeness::Truncated;     // ended before IEND
            hdr[i] = static_cast<unsigned char>(b);
        }
        const std::uint32_t len = static_cast<std::uint32_t>(hdr[0]) << 24 | static_cast<std::uint32_t>(hdr[1]) << 16 |
                                  static_cast<std::uint32_t>(hdr[2]) << 8 | hdr[3];
        if (len > 0x7FFFFFFFu) return Completeness::Malformed;
        for (int i = 4; i < 8; ++i) {
            const unsigned char c = hdr[i];
            if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))) return Completeness::Malformed;
        }
        const bool ihdr = std::memcmp(hdr + 4, "IHDR", 4) == 0;
        const bool cgbi = std::memcmp(hdr + 4, "CgBI", 4) == 0;
        if (!sawIhdr) {
            if (cgbi && visited == 0) sawCgbi = true;
            else if (!ihdr || len != 13 || (visited != 0 && !(visited == 1 && sawCgbi)))
                return Completeness::Malformed;
            else sawIhdr = true;
        } else if (ihdr || cgbi) return Completeness::Malformed;
        const std::uint64_t next = pos + 8 + static_cast<std::uint64_t>(len) + 4;   // header + data + CRC
        if (next > size) return Completeness::Truncated;
        if (std::memcmp(hdr + 4, "IDAT", 4) == 0) sawIdat = true;
        if (std::memcmp(hdr + 4, "IEND", 4) == 0) {
            if (len != 0 || !sawIhdr || !sawIdat) return Completeness::Malformed;
            // The last CRC byte must really be readable: a reported size that is larger than the file
            // would otherwise let the header at the end of a window vouch for bytes never read.
            const int last = u8(next - 1);
            if (last == -2) return Completeness::Unknown;
            if (last < 0) return Completeness::Truncated;
            return Completeness::Complete;
        }
        pos = next;
    }
    return Completeness::Unknown;
}

// f may be positioned anywhere. fileSize is the size reported by the filesystem.
inline Completeness structure(std::FILE* f, Container kind, std::uint64_t fileSize) {
    if (kind == Container::Other) return Completeness::Complete;   // outside this helper
    FileSource src{f};
    return kind == Container::Png ? pngStructure(src, fileSize) : jpegStructure(src, fileSize);
}

// Convenience: open path, sniff, walk. Unknown if the file cannot be read.
inline Completeness fileStructure(const char* path, std::uint64_t fileSize, Container* kindOut = nullptr) {
    std::FILE* f = std::fopen(path, "rb");
    if (!f) return Completeness::Unknown;
    unsigned char head[8] = {};
    const std::size_t got = std::fread(head, 1, sizeof(head), f);
    // A short read of a file that should have 8 bytes is an I/O problem, not "some other format".
    if (got != (fileSize < sizeof(head) ? static_cast<std::size_t>(fileSize) : sizeof(head))) {
        std::fclose(f);
        return Completeness::Unknown;
    }
    const Container kind = sniff(head, got);
    if (kindOut) *kindOut = kind;
    const Completeness c = structure(f, kind, fileSize);
    std::fclose(f);
    return c;
}

}  // namespace steamgriddb::completeness
