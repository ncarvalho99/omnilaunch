#pragma once
// Shared classification of a failed metadata request. Pure: depends only
// on the exception the transport threw, so both callers (GameMetadataClient and
// the WiiUMenuApp summary fetch) apply one policy.
//
// Policy: an authentication or authorization
// rejection must never trigger a fallback intended to get around it.
//   AuthRejected (401/403)  stop; no fallback; credentials never leave the first host
//   RateLimited  (429)      stop; no fallback (same backend); surface Retry-After
//   NotFound     (404)      alternate authorised source MAY be tried
//   ServerError  (5xx)      one bounded fallback
//   Timeout/Network         one bounded fallback
//   Offline                 no fallback (the legacy host is on the same network)
//   Cancelled               stop, never reported as a failure
#include <exception>
#include <functional>
#include <string>

#include "themeshop/ThemeHttp.hpp"

namespace metadata {

enum class Failure {
    None,
    Cancelled,
    AuthRejected,
    RateLimited,
    NotFound,
    ServerError,
    Timeout,
    Network,
    Offline,
    Other,
};

struct Classified {
    Failure kind = Failure::Other;
    long httpCode = 0;
    double retryAfterSeconds = 0.0;
};

inline bool contains(const std::string& s, const char* needle) {
    return s.find(needle) != std::string::npos;
}

// Parses "HTTP error NNN" (what ThemeHttp throws) so a message built by an older
// transport or a test double classifies identically to the typed HttpError.
inline long httpCodeFromMessage(const std::string& msg) {
    const std::string key = "HTTP error ";
    const std::size_t at = msg.find(key);
    if (at == std::string::npos) return 0;
    long code = 0;
    std::size_t i = at + key.size(), digits = 0;
    while (i < msg.size() && msg[i] >= '0' && msg[i] <= '9' && digits < 4) {
        code = code * 10 + (msg[i] - '0');
        ++i; ++digits;
    }
    return digits == 3 ? code : 0;
}

inline Classified classify(const std::exception& ex) {
    Classified c;
    if (dynamic_cast<const themeshop::http::Cancelled*>(&ex)) {
        c.kind = Failure::Cancelled;
        return c;
    }
    const std::string msg = ex.what();
    if (contains(msg, "cancelled") || contains(msg, "Cancelled")) {
        c.kind = Failure::Cancelled;
        return c;
    }
    if (const auto* he = dynamic_cast<const themeshop::http::HttpError*>(&ex)) {
        c.httpCode = he->code();
        c.retryAfterSeconds = he->retryAfterSeconds();
    } else {
        c.httpCode = httpCodeFromMessage(msg);
        if (c.httpCode == 0) {
            if (contains(msg, "401") && (contains(msg, "Unauthorized") || contains(msg, "HTTP")))
                c.httpCode = 401;
            else if (contains(msg, "403") && (contains(msg, "Forbidden") || contains(msg, "HTTP")))
                c.httpCode = 403;
            else if (contains(msg, "Unauthorized")) c.httpCode = 401;
            else if (contains(msg, "Forbidden")) c.httpCode = 403;
        }
    }
    if (c.httpCode == 401 || c.httpCode == 403) { c.kind = Failure::AuthRejected; return c; }
    if (c.httpCode == 429) { c.kind = Failure::RateLimited; return c; }
    if (c.httpCode == 404) { c.kind = Failure::NotFound; return c; }
    if (c.httpCode >= 500 && c.httpCode < 600) { c.kind = Failure::ServerError; return c; }
    if (c.httpCode == 408 || c.httpCode == 425) { c.kind = Failure::Timeout; return c; }
    if (contains(msg, "Internet connection is not ready")) { c.kind = Failure::Offline; return c; }
    if (contains(msg, "timed out") || contains(msg, "timeout") || contains(msg, "Timeout") ||
        contains(msg, "deadline exceeded")) { c.kind = Failure::Timeout; return c; }
    if (contains(msg, "resolve host") || contains(msg, "Could not resolve") ||
        contains(msg, "connection refused") || contains(msg, "failed to connect") ||
        contains(msg, "HTTP request failed") || contains(msg, "runtime is unavailable") ||
        contains(msg, "unavailable")) { c.kind = Failure::Network; return c; }
    c.kind = Failure::Other;
    return c;
}

// May the caller try the alternate (legacy) authority after this failure?
inline bool mayFallBack(Failure f) {
    return f == Failure::NotFound || f == Failure::ServerError ||
           f == Failure::Timeout || f == Failure::Network;
}

// A failure that the user can fix or must be told about, as opposed to one that
// resolves itself. Never persist any of these as an authoritative "no metadata".
inline bool isAuthoritativeAbsence(Failure f) { return f == Failure::None; }

// Seconds the caller should wait before asking again for the same title.
inline float cooldownSeconds(const Classified& c) {
    switch (c.kind) {
        case Failure::AuthRejected: return 300.f;      // retrying cannot help soon
        case Failure::RateLimited: {
            const double ra = c.retryAfterSeconds > 0.0 ? c.retryAfterSeconds : 60.0;
            return static_cast<float>(ra < 5.0 ? 5.0 : (ra > 300.0 ? 300.0 : ra));
        }
        case Failure::Offline: return 20.f;
        default: return 60.f;
    }
}

// One primary request with at most one authorised fallback, under the policy
// above. The legacy host is an official destination with the same credential
// authority (service_endpoints.hpp), but it is only consulted for NotFound,
// 5xx, timeout and network failures. On failure the typed cause is stored in
// *failure and the original exception is rethrown unchanged.
using Transport = std::function<std::string(const std::string& url)>;

struct FetchOutcome {
    std::string body;
    bool usedFallback = false;
};

inline FetchOutcome getWithFallback(const Transport& get, const std::string& primaryUrl,
                                    const std::string& fallbackUrl, Classified* failure = nullptr) {
    FetchOutcome out;
    try {
        out.body = get(primaryUrl);
        return out;
    } catch (const std::exception& ex) {
        const Classified cls = classify(ex);
        if (failure) *failure = cls;
        if (!mayFallBack(cls.kind)) throw;
    }
    try {
        out.body = get(fallbackUrl);
        out.usedFallback = true;
        return out;
    } catch (const std::exception& ex) {
        if (failure) *failure = classify(ex);
        throw;
    }
}

} // namespace metadata
