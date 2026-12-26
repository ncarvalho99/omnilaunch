#pragma once
// Retry policy for NetService requests (HomeNX G1, C-NET-1). Pure; covered by
// network unit tests.

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace net {

/// HTTP statuses worth another attempt: rate limit and server-side failures.
inline bool retryableStatus(long status) {
    return status == 408 || status == 425 || status == 429 || status == 500 ||
           status == 502 || status == 503 || status == 504;
}

/// Delay before attempt `attempt` (1 = the first retry). Exponential from
/// 500 ms, capped at 8 s; a server Retry-After (seconds) wins up to 30 s.
inline std::uint32_t backoffMs(int attempt, double retryAfterSeconds = 0.0) {
    if (retryAfterSeconds > 0.0)
        return static_cast<std::uint32_t>(std::min(retryAfterSeconds, 30.0) * 1000.0);
    const int shift = std::clamp(attempt - 1, 0, 4);
    return std::min<std::uint32_t>(500u << shift, 8000u);
}

/// Parses one raw response header line ("Retry-After: 120\r\n"). Only the
/// delta-seconds form is honoured (an HTTP-date is ignored: it would need a clock
/// the console does not reliably have). Returns 0 when absent or malformed;
/// values are capped at 30 s by backoffMs()/callers, never trusted verbatim.
inline double parseRetryAfterHeader(const char* line, std::size_t len) {
    static const char kName[] = "retry-after:";
    constexpr std::size_t kNameLen = sizeof(kName) - 1;
    if (!line || len <= kNameLen) return 0.0;
    for (std::size_t i = 0; i < kNameLen; ++i) {
        char c = line[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
        if (c != kName[i]) return 0.0;
    }
    std::size_t i = kNameLen;
    while (i < len && (line[i] == ' ' || line[i] == '\t')) ++i;
    double value = 0.0;
    std::size_t digits = 0;
    while (i < len && line[i] >= '0' && line[i] <= '9' && digits < 7) {
        value = value * 10.0 + (line[i] - '0');
        ++i; ++digits;
    }
    if (digits == 0) return 0.0;
    while (i < len && (line[i] == ' ' || line[i] == '\t' || line[i] == '\r' || line[i] == '\n')) ++i;
    return i == len ? value : 0.0;   // trailing junk (e.g. an HTTP-date) => ignore
}

} // namespace net
