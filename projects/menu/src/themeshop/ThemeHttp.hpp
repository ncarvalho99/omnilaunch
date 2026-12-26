#pragma once

#include <atomic>
#include <cstdint>
#include <cstddef>
#include <list>
#include <stdexcept>
#include <string>
#include <functional>
#include <vector>

namespace themeshop::http {

using ProgressCallback = std::function<void(std::uint64_t downloaded,
                                            std::uint64_t total)>;

bool initialize();
void shutdown();
bool isInitialized();

// Terminal cancel: the menu is handing control to another applet/application
// or exiting. Aborts every request and refuses new ones for the rest of the
// process. Partial files are removed by getToFile(); transition latency takes
// priority over a background transfer.
void cancelPendingRequests();

// Frontend scope. Each request belongs to the scope open when it started.
// closeFrontendScope() aborts that frontend's requests and refuses new ones;
// openFrontendScope() lets the next frontend use the network again. Neither
// clears a terminal cancel. HomeCore calls these around each frontend.
void openFrontendScope();
void closeFrontendScope();

// The process-wide scope above, shared with NetService (HomeNX G1) so one
// frontend switch / launch hand-off cancels every network user the same way.
class CancelScope;
CancelScope& cancelScope();

// Thrown when a request stops because it was cancelled (frontend scope,
// terminal cancel, or the per-transfer flag below). Lets callers tell a user
// cancel from a real failure without re-reading a flag that may have been
// raised after the failure.
struct Cancelled : std::runtime_error {
    Cancelled() : std::runtime_error("HTTP request cancelled") {}
};

// Thrown when an HTTP response body exceeds the caller-specified size limit.
// Distinguishes an oversized response from a generic network or server failure
// so callers can reject the transfer without pointless retries.
struct ExceededLimit : std::runtime_error {
    explicit ExceededLimit(std::size_t limit = 0)
        : std::runtime_error("HTTP response exceeded size limit" +
                             (limit > 0 ? ": " + std::to_string(limit) + " bytes" : ""))
        , m_limit(limit) {}
    std::size_t limit() const noexcept { return m_limit; }
private:
    std::size_t m_limit = 0;
};

// Thrown when memory allocation fails while buffering an HTTP response.
// Inherits std::bad_alloc so catch(const std::bad_alloc&) handles it uniformly.
struct AllocationFailure : std::bad_alloc {
    const char* what() const noexcept override {
        return "HTTP response buffer allocation failed";
    }
};

// Thrown when an HTTP request returns a non-2xx status code.
struct HttpError : std::runtime_error {
    explicit HttpError(long code, const std::string& msg = "", double retryAfterSeconds = 0.0)
        : std::runtime_error(!msg.empty() ? msg : ("HTTP error " + std::to_string(code)))
        , m_code(code)
        , m_retryAfter(retryAfterSeconds) {}
    long code() const noexcept { return m_code; }
    // Server Retry-After in seconds (delta form only); 0 when not supplied.
    double retryAfterSeconds() const noexcept { return m_retryAfter; }
private:
    long m_code = 0;
    double m_retryAfter = 0.0;
};

// Typed status for inspecting results without exception throwing.
enum class ResultStatus {
    Ok,
    Cancelled,
    ExceededLimit,
    AllocationFailure,
    NetworkError,
    HttpError
};

struct HttpResult {
    ResultStatus status = ResultStatus::NetworkError;
    long httpCode = 0;
    std::vector<std::uint8_t> bytes;
    std::string error;

    constexpr explicit operator bool() const noexcept { return status == ResultStatus::Ok; }
};

// Per-transfer cancel for every request made on this thread while it is
// alive (getBytes/getText/postJson/getToFile). A worker that runs a whole
// install sets it once instead of threading a flag through every call.
class ThreadCancelGuard {
public:
    explicit ThreadCancelGuard(const std::atomic<bool>* cancel);
    ~ThreadCancelGuard();
    ThreadCancelGuard(const ThreadCancelGuard&) = delete;
    ThreadCancelGuard& operator=(const ThreadCancelGuard&) = delete;
private:
    const std::atomic<bool>* m_previous;
};

std::vector<std::uint8_t> getBytes(const std::string& url,
                                   const std::list<std::string>& headers = {},
                                   const ProgressCallback& onProgress = {});

// Bounded response body for untrusted JSON and image endpoints. Aborts while
// receiving, before allocating beyond maxBytes; redirects retain the same
// official-host restrictions as getBytes.
std::vector<std::uint8_t> getBytesLimited(const std::string& url, std::size_t maxBytes,
                                         const std::list<std::string>& headers = {});

// Typed non-throwing alternative to getBytesLimited.
HttpResult getBytesResult(const std::string& url, std::size_t maxBytes = 0,
                          const std::list<std::string>& headers = {},
                          const ProgressCallback& onProgress = {});

// Grava a resposta direto em disco, sem passar pela memoria.
//
// Devolve o total de bytes escritos. Lanca em erro de HTTP ou de escrita.
std::uint64_t getToFile(const std::string& url,
                        const std::string& destinationPath,
                        const std::function<void(std::uint64_t, std::uint64_t)>& onProgress = {},
                        // Optional per-transfer cancel (user pressed Cancel/HOME). Checked by
                        // the transfer callbacks; no retry after it is set.
                        const std::atomic<bool>* cancel = nullptr);

std::string getText(const std::string& url,
                    const std::list<std::string>& headers = {});

// Connection test (HomeNX G4, requirement C-NET-7) against the project's own
// server, whose /speedtest/ endpoints require the client key.
enum class SpeedProbeKind { Ping, Download, Upload };
struct SpeedProbeResult {
    bool ok = false;
    bool cancelled = false;
    long status = 0;
    std::uint64_t bytes = 0;  ///< payload moved (download/upload)
    double seconds = 0.0;     ///< transfer time, excluding connection setup
    double rttMs = 0.0;       ///< ping: best request round trip on a warm connection
    std::string error;
    /// Kilobits per second, or -1 when the run moved too little to tell.
    int kbps() const {
        if (!ok || bytes < 64 * 1024 || seconds <= 0.0) return -1;
        return static_cast<int>(static_cast<double>(bytes) * 8.0 / 1000.0 / seconds);
    }
};
SpeedProbeResult speedProbe(SpeedProbeKind kind, long limitMs, const std::atomic<bool>* cancel = nullptr);

std::string postJson(const std::string& url,
                     const std::string& jsonBody,
                     const std::list<std::string>& headers = {});

} // namespace themeshop::http
