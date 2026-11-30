#include "config_backup.hpp"

#ifdef __SWITCH__
#include <switchu/file_log.hpp>
#include <switchu/sd_commit.hpp>
#include <switch.h>
#else
#include <chrono>
#include <thread>
namespace switchu {
struct FileLog {
    template<typename... Args>
    static void log(const char*, Args...) {}
};
inline bool commitSdCard(const char*) { return true; }
} // namespace switchu
#endif

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <vector>

namespace switchu::daemon::config_backup {

namespace test_hooks {
static Faults g_faults;
void setFaults(const Faults& faults) { g_faults = faults; }
void resetFaults() { g_faults = Faults{}; }
} // namespace test_hooks

namespace {

bool faultMatches(const std::string& path) {
    if (!test_hooks::g_faults.targetFilter) return true;
    return path.find(test_hooks::g_faults.targetFilter) != std::string::npos;
}

constexpr const char* kDefaultConfigParent     = "sdmc:/config";
constexpr const char* kDefaultConfigRoot       = "sdmc:/config/OmniLaunch";
constexpr const char* kDefaultBackupParent     = "sdmc:/backup";
constexpr const char* kDefaultBackupRoot       = "sdmc:/backup/OmniLaunch";
constexpr const char* kDefaultLegacyBackupRoot = "sdmc:/backup/SwitchU";

constexpr const char* kConfigFile = "config.json";
constexpr const char* kPartSuffix = ".omnilaunch-part";
constexpr const char* kBakSuffix  = ".omnilaunch-bak";

constexpr off_t kCompareContentsBelow = 256 * 1024;
constexpr off_t kMaxConfigSizeBytes   = 1024 * 1024; // 1 MB upper bound for config.json

constexpr unsigned kMaxBackupRetries = 2;

struct Stats {
    unsigned copied = 0;
    unsigned unchanged = 0;
    unsigned failed = 0;
    unsigned long long bytes = 0;
};

unsigned char g_bufferA[32 * 1024];
unsigned char g_bufferB[32 * 1024];

std::string g_customConfigRoot;
std::string g_customBackupRoot;
std::string g_customLegacyBackupRoot;

std::string getConfigRoot() {
    return g_customConfigRoot.empty() ? std::string(kDefaultConfigRoot) : g_customConfigRoot;
}

std::string getConfigParent() {
    if (!g_customConfigRoot.empty()) {
        const auto idx = g_customConfigRoot.find_last_of("/\\");
        return idx != std::string::npos ? g_customConfigRoot.substr(0, idx) : g_customConfigRoot;
    }
    return kDefaultConfigParent;
}

std::string getBackupRoot() {
    return g_customBackupRoot.empty() ? std::string(kDefaultBackupRoot) : g_customBackupRoot;
}

std::string getBackupParent() {
    if (!g_customBackupRoot.empty()) {
        const auto idx = g_customBackupRoot.find_last_of("/\\");
        return idx != std::string::npos ? g_customBackupRoot.substr(0, idx) : g_customBackupRoot;
    }
    return kDefaultBackupParent;
}

std::string getLegacyBackupRoot() {
    return g_customLegacyBackupRoot.empty() ? std::string(kDefaultLegacyBackupRoot) : g_customLegacyBackupRoot;
}

#ifdef __SWITCH__
static Thread g_backupThread = {};
alignas(0x1000) static u8 g_backupThreadStack[32 * 1024];
#else
static std::thread g_backupThread;
#endif

static std::atomic<bool> g_backupRunning{false};
static std::atomic<bool> g_backupStarted{false};
static std::atomic<bool> g_backupScheduled{false};
static std::atomic<bool> g_backupCompleted{false};
static std::atomic<bool> g_cancelRequested{false};
static std::atomic<bool> g_pauseRequested{false};
static std::atomic<bool> g_gameForegroundPaused{false};
static std::atomic<BackupState> g_backupState{BackupState::Idle};
static std::atomic<unsigned> g_backupRetryCount{0};

static std::atomic<PausePredicate> g_pausePredicate{nullptr};
static std::mutex g_workerMutex;

inline void sleepMs(unsigned ms) {
#ifdef __SWITCH__
    svcSleepThread(static_cast<u64>(ms) * 1'000'000ULL);
#else
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
#endif
}

bool isPaused() {
    const auto pred = g_pausePredicate.load();
    return g_pauseRequested.load() ||
           g_gameForegroundPaused.load() ||
           (pred && pred());
}

bool shouldAbortOrYield() {
    if (g_cancelRequested.load())
        return true;
    while (!g_cancelRequested.load() && isPaused()) {
        sleepMs(50);
    }
    if (g_cancelRequested.load())
        return true;
    sleepMs(2);
    return false;
}

bool endsWith(const char* value, const char* suffix) {
    const std::size_t valueLength = std::strlen(value);
    const std::size_t suffixLength = std::strlen(suffix);
    return valueLength >= suffixLength
        && std::strcmp(value + valueLength - suffixLength, suffix) == 0;
}

// Bounded JSON syntax validator for config.json (must be an object {...})
class JsonValidator {
public:
    explicit JsonValidator(const char* data, std::size_t len)
        : m_data(data), m_len(len), m_pos(0), m_depth(0) {}

    bool validateObjectRoot() {
        skipWhitespace();
        if (m_pos >= m_len) return false;
        if (m_data[m_pos] != '{') return false;
        if (!parseObject()) return false;
        skipWhitespace();
        return m_pos == m_len; // No trailing garbage
    }

private:
    const char* m_data;
    std::size_t m_len;
    std::size_t m_pos;
    int m_depth;
    static constexpr int kMaxDepth = 32;

    void skipWhitespace() {
        while (m_pos < m_len) {
            char c = m_data[m_pos];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                ++m_pos;
            } else {
                break;
            }
        }
    }

    bool parseValue() {
        if (m_depth > kMaxDepth) return false;
        skipWhitespace();
        if (m_pos >= m_len) return false;

        char c = m_data[m_pos];
        if (c == '{') return parseObject();
        if (c == '[') return parseArray();
        if (c == '"') return parseString();
        if (c == 't' || c == 'f') return parseBool();
        if (c == 'n') return parseNull();
        if (c == '-' || (c >= '0' && c <= '9')) return parseNumber();

        return false;
    }

    bool parseObject() {
        if (m_depth >= kMaxDepth) return false;
        ++m_depth;
        ++m_pos; // consume '{'
        skipWhitespace();
        if (m_pos < m_len && m_data[m_pos] == '}') {
            ++m_pos;
            --m_depth;
            return true;
        }

        while (m_pos < m_len) {
            skipWhitespace();
            if (m_pos >= m_len || m_data[m_pos] != '"') {
                --m_depth;
                return false;
            }
            if (!parseString()) {
                --m_depth;
                return false;
            }
            skipWhitespace();
            if (m_pos >= m_len || m_data[m_pos] != ':') {
                --m_depth;
                return false;
            }
            ++m_pos; // consume ':'
            if (!parseValue()) {
                --m_depth;
                return false;
            }
            skipWhitespace();
            if (m_pos < m_len && m_data[m_pos] == ',') {
                ++m_pos;
                skipWhitespace();
                if (m_pos < m_len && m_data[m_pos] == '}') {
                    --m_depth;
                    return false; // Trailing comma
                }
            } else if (m_pos < m_len && m_data[m_pos] == '}') {
                ++m_pos;
                --m_depth;
                return true;
            } else {
                --m_depth;
                return false;
            }
        }

        --m_depth;
        return false;
    }

    bool parseArray() {
        if (m_depth >= kMaxDepth) return false;
        ++m_depth;
        ++m_pos; // consume '['
        skipWhitespace();
        if (m_pos < m_len && m_data[m_pos] == ']') {
            ++m_pos;
            --m_depth;
            return true;
        }

        while (m_pos < m_len) {
            if (!parseValue()) {
                --m_depth;
                return false;
            }
            skipWhitespace();
            if (m_pos < m_len && m_data[m_pos] == ',') {
                ++m_pos;
                skipWhitespace();
                if (m_pos < m_len && m_data[m_pos] == ']') {
                    --m_depth;
                    return false; // Trailing comma
                }
            } else if (m_pos < m_len && m_data[m_pos] == ']') {
                ++m_pos;
                --m_depth;
                return true;
            } else {
                --m_depth;
                return false;
            }
        }

        --m_depth;
        return false;
    }

    bool parseString() {
        if (m_pos >= m_len || m_data[m_pos] != '"') return false;
        ++m_pos; // consume '"'
        while (m_pos < m_len) {
            char c = m_data[m_pos++];
            if (c == '"') return true;
            if (static_cast<unsigned char>(c) < 0x20) return false; // unescaped control character
            if (c == '\\') {
                if (m_pos >= m_len) return false;
                char esc = m_data[m_pos++];
                if (esc == '"' || esc == '\\' || esc == '/' || esc == 'b' ||
                    esc == 'f' || esc == 'n' || esc == 'r' || esc == 't') {
                    // valid escape
                } else if (esc == 'u') {
                    for (int i = 0; i < 4; ++i) {
                        if (m_pos >= m_len) return false;
                        char h = m_data[m_pos++];
                        if (!((h >= '0' && h <= '9') ||
                              (h >= 'a' && h <= 'f') ||
                              (h >= 'A' && h <= 'F'))) {
                            return false;
                        }
                    }
                } else {
                    return false;
                }
            }
        }
        return false;
    }

    bool parseBool() {
        if (m_pos + 4 <= m_len && std::memcmp(m_data + m_pos, "true", 4) == 0) {
            m_pos += 4;
            return true;
        }
        if (m_pos + 5 <= m_len && std::memcmp(m_data + m_pos, "false", 5) == 0) {
            m_pos += 5;
            return true;
        }
        return false;
    }

    bool parseNull() {
        if (m_pos + 4 <= m_len && std::memcmp(m_data + m_pos, "null", 4) == 0) {
            m_pos += 4;
            return true;
        }
        return false;
    }

    bool parseNumber() {
        std::size_t start = m_pos;
        if (m_pos < m_len && m_data[m_pos] == '-') ++m_pos;
        if (m_pos >= m_len) return false;

        if (m_data[m_pos] == '0') {
            ++m_pos;
            if (m_pos < m_len && m_data[m_pos] >= '0' && m_data[m_pos] <= '9') {
                return false; // Leading zero not allowed
            }
        } else if (m_data[m_pos] >= '1' && m_data[m_pos] <= '9') {
            while (m_pos < m_len && m_data[m_pos] >= '0' && m_data[m_pos] <= '9') {
                ++m_pos;
            }
        } else {
            return false;
        }

        if (m_pos < m_len && m_data[m_pos] == '.') {
            ++m_pos;
            if (m_pos >= m_len || m_data[m_pos] < '0' || m_data[m_pos] > '9') return false;
            while (m_pos < m_len && m_data[m_pos] >= '0' && m_data[m_pos] <= '9') {
                ++m_pos;
            }
        }

        if (m_pos < m_len && (m_data[m_pos] == 'e' || m_data[m_pos] == 'E')) {
            ++m_pos;
            if (m_pos < m_len && (m_data[m_pos] == '+' || m_data[m_pos] == '-')) ++m_pos;
            if (m_pos >= m_len || m_data[m_pos] < '0' || m_data[m_pos] > '9') return false;
            while (m_pos < m_len && m_data[m_pos] >= '0' && m_data[m_pos] <= '9') {
                ++m_pos;
            }
        }

        return m_pos > start;
    }
};

bool excludedDirectory(const std::string& relative, const char* name) {
    return relative.empty()
        && (std::strcmp(name, "update") == 0
            || std::strcmp(name, "uninstall") == 0
            || std::strcmp(name, "control_cache") == 0
            || std::strcmp(name, "cache") == 0
            || std::strcmp(name, "tmp") == 0
            || std::strcmp(name, "logs") == 0);
}

bool excludedFile(const char* name) {
    if (std::strcmp(name, "leave_frame.bin") == 0) return true;
    if (std::strcmp(name, "discord_accounts.json") == 0) return true;
    if (endsWith(name, ".rgba-cache")) return true;
    if (endsWith(name, kBakSuffix)) return true;
    if (endsWith(name, kPartSuffix)) return true;
    if (endsWith(name, ".switchu-part")) return true;
    if (endsWith(name, ".switchu-bak")) return true;
    if (endsWith(name, ".rollback")) return true;
    if (name[0] == '.' && endsWith(name, ".tmp")) return true;
    return endsWith(name, ".log") || std::strcmp(name, "log.txt") == 0
        || std::strncmp(name, "log.txt.", 8) == 0
        || endsWith(name, ".tmp") || endsWith(name, ".part");
}

bool isMedia(const char* name) {
    static constexpr const char* kMedia[] = {
        ".png", ".jpg", ".jpeg", ".webp", ".gif", ".bmp", ".img", ".dds",
        ".mp3", ".ogg", ".wav", ".flac", ".bfstm", ".mp4", ".ttf", ".otf",
    };
    for (const char* extension : kMedia)
        if (endsWith(name, extension))
            return true;
    return false;
}

bool fileStat(const std::string& path, off_t& size, time_t& modified) {
    struct stat info {};
    if (stat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode))
        return false;
    size = info.st_size;
    modified = info.st_mtime;
    return true;
}

bool exists(const std::string& path) {
    struct stat info {};
    return stat(path.c_str(), &info) == 0;
}

bool ensureDirectory(const std::string& path) {
    if (mkdir(path.c_str(), 0777) == 0 || errno == EEXIST)
        return true;
    struct stat info {};
    return stat(path.c_str(), &info) == 0 && S_ISDIR(info.st_mode);
}

bool sameContents(const std::string& a, const std::string& b) {
    std::FILE* fa = std::fopen(a.c_str(), "rb");
    std::FILE* fb = fa ? std::fopen(b.c_str(), "rb") : nullptr;
    bool same = fa && fb;
    std::size_t totalCompared = 0;
    while (same) {
        if (shouldAbortOrYield()) {
            same = false;
            break;
        }
        const std::size_t ra = std::fread(g_bufferA, 1, sizeof(g_bufferA), fa);
        const std::size_t rb = std::fread(g_bufferB, 1, sizeof(g_bufferB), fb);
        if (ra != rb || std::memcmp(g_bufferA, g_bufferB, ra) != 0) {
            same = false;
        } else if (ra == 0) {
            break;
        }
        totalCompared += ra;
        if (test_hooks::g_faults.onChunkCompared) {
            test_hooks::g_faults.onChunkCompared(totalCompared);
        }
    }
    if (fa) std::fclose(fa);
    if (fb) std::fclose(fb);
    return same;
}

bool upToDate(const std::string& source, off_t sourceSize, time_t sourceModified,
              const std::string& destination, bool compareContents) {
    off_t destinationSize = 0;
    time_t destinationModified = 0;
    if (!fileStat(destination, destinationSize, destinationModified)
        || destinationSize != sourceSize)
        return false;
    if (!compareContents) {
        if (sourceModified > 0 && destinationModified > 0)
            return destinationModified >= sourceModified;
        if (sourceSize > kCompareContentsBelow)
            return true;
    }
    return sameContents(source, destination);
}

// Safe replacement with pre-replacement staging:
// 1. Writes to destination + .omnilaunch-part
// 2. Verifies size and mtime stability of source
// 3. Verifies validity if file is config.json
// 4. Stages destination to destination + .omnilaunch-bak
// 5. Renames part over destination
// 6. Removes bak on success, rolls back bak on failure
bool copyFile(const std::string& source, const std::string& destination, Stats& stats) {
    const std::string part = destination + kPartSuffix;
    const std::string bak = destination + kBakSuffix;

    off_t srcSizeBefore = 0;
    time_t srcMtimeBefore = 0;
    if (!fileStat(source, srcSizeBefore, srcMtimeBefore) || srcSizeBefore < 0) {
        ++stats.failed;
        return false;
    }

    std::FILE* in = std::fopen(source.c_str(), "rb");
    if (!in) {
        ++stats.failed;
        return false;
    }

    std::FILE* out = std::fopen(part.c_str(), "wb");
    if (!out) {
        std::fclose(in);
        ++stats.failed;
        return false;
    }

    bool ok = true;
    unsigned long long written = 0;
    while (ok) {
        if (shouldAbortOrYield()) {
            ok = false;
            break;
        }
        const std::size_t r = std::fread(g_bufferA, 1, sizeof(g_bufferA), in);
        if (r == 0) {
            ok = !std::ferror(in);
            break;
        }
        if (std::fwrite(g_bufferA, 1, r, out) != r) {
            ok = false;
            break;
        }
        written += r;
        if (test_hooks::g_faults.onChunkCopied) {
            test_hooks::g_faults.onChunkCopied(static_cast<std::size_t>(written));
        }
        if (test_hooks::g_faults.modifySourceDuringCopy && faultMatches(source)) {
            test_hooks::g_faults.modifySourceDuringCopy = false;
            // Append a byte to source to simulate concurrent mutation during copy
            std::FILE* fmut = std::fopen(source.c_str(), "ab");
            if (fmut) {
                std::fputc('!', fmut);
                std::fclose(fmut);
            }
        }
    }
    std::fclose(in);
    if (std::fflush(out) != 0 || std::fclose(out) != 0)
        ok = false;

    if (ok && written != static_cast<unsigned long long>(srcSizeBefore)) {
        ok = false;
    }

    off_t srcSizeAfter = 0;
    time_t srcMtimeAfter = 0;
    if (ok) {
        if (!fileStat(source, srcSizeAfter, srcMtimeAfter) ||
            srcSizeAfter != srcSizeBefore ||
            srcMtimeAfter != srcMtimeBefore) {
            ok = false; // Source changed during copy
        }
    }

    // If destination is config.json, validate staged part file as valid JSON
    if (ok && endsWith(destination.c_str(), kConfigFile)) {
        if (validateConfigFile(part) != ConfigStatus::Valid) {
            ok = false;
            switchu::FileLog::log("[backup] staged config %s failed JSON validation", part.c_str());
        }
    }

    if (!ok) {
        std::remove(part.c_str());
        ++stats.failed;
        switchu::FileLog::log("[backup] copy verification failed: %s", source.c_str());
        return false;
    }

    // Critical replacement sequence (bounded and atomic)
    const bool destExists = exists(destination);
    bool stagedOld = false;
    if (destExists) {
        std::remove(bak.c_str());
        if ((test_hooks::g_faults.failStagingRename && faultMatches(destination)) ||
            std::rename(destination.c_str(), bak.c_str()) != 0) {
            std::remove(part.c_str());
            ++stats.failed;
            switchu::FileLog::log("[backup] failed staging previous %s errno=%d", destination.c_str(), errno);
            return false;
        }
        stagedOld = true;
    }

    if (test_hooks::g_faults.interruptAfterStaging && faultMatches(destination)) {
        // Simulate crash right after staging destination to .bak
        ++stats.failed;
        switchu::FileLog::log("[backup] FAULT: simulated interruption after staging %s", bak.c_str());
        return false;
    }

    if (!(test_hooks::g_faults.failFinalRename && faultMatches(destination)) &&
        std::rename(part.c_str(), destination.c_str()) == 0) {
        if (stagedOld) {
            std::remove(bak.c_str());
        }
        ++stats.copied;
        stats.bytes += written;
        return true;
    } else {
        if (stagedOld) {
            if ((test_hooks::g_faults.failRollbackRename && faultMatches(destination)) ||
                std::rename(bak.c_str(), destination.c_str()) != 0) {
                switchu::FileLog::log("[backup] CRITICAL: rollback rename failed %s -> %s errno=%d",
                                      bak.c_str(), destination.c_str(), errno);
                // bak remains on disk for orphan recovery on next run
            }
        }
        std::remove(part.c_str());
        ++stats.failed;
        switchu::FileLog::log("[backup] copy failed: rename %s -> %s errno=%d",
                              part.c_str(), destination.c_str(), errno);
        return false;
    }
}

void mirror(const std::string& sourceDir, const std::string& destinationDir,
            const std::string& relative, Stats& stats, bool restoring) {
    if (shouldAbortOrYield())
        return;

    if (!ensureDirectory(destinationDir)) {
        ++stats.failed;
        switchu::FileLog::log("[backup] cannot create %s errno=%d",
                              destinationDir.c_str(), errno);
        return;
    }

    DIR* dir = opendir(sourceDir.c_str());
    if (!dir) {
        ++stats.failed;
        switchu::FileLog::log("[backup] cannot open %s errno=%d", sourceDir.c_str(), errno);
        return;
    }

    while (const dirent* entry = readdir(dir)) {
        if (shouldAbortOrYield())
            break;

        const char* name = entry->d_name;
        if (std::strcmp(name, ".") == 0 || std::strcmp(name, "..") == 0)
            continue;

        const std::string source = sourceDir + "/" + name;
        const std::string destination = destinationDir + "/" + name;
        struct stat info {};
        if (stat(source.c_str(), &info) != 0)
            continue;

        if (S_ISDIR(info.st_mode)) {
            if (!excludedDirectory(relative, name))
                mirror(source, destination, relative + name + "/", stats, restoring);
            continue;
        }

        if (!S_ISREG(info.st_mode) || excludedFile(name))
            continue;

        if (relative.empty() && std::strcmp(name, kConfigFile) == 0)
            continue; // config.json is copied last

        const bool compareContents = restoring || !isMedia(name);
        if (upToDate(source, info.st_size, info.st_mtime, destination, compareContents))
            ++stats.unchanged;
        else
            copyFile(source, destination, stats);
    }
    closedir(dir);
}

void copyConfigFileLast(const std::string& sourceRoot, const std::string& destinationRoot,
                        Stats& stats) {
    const std::string source = sourceRoot + "/" + kConfigFile;
    const std::string destination = destinationRoot + "/" + kConfigFile;
    off_t size = 0;
    time_t modified = 0;
    if (!fileStat(source, size, modified))
        return;
    if (upToDate(source, size, modified, destination, true))
        ++stats.unchanged;
    else
        copyFile(source, destination, stats);
}

void cleanupCompletedThreadLocked() {
    if (g_backupStarted.load() && !g_backupRunning.load()) {
#ifdef __SWITCH__
        threadWaitForExit(&g_backupThread);
        threadClose(&g_backupThread);
#else
        if (g_backupThread.joinable()) {
            g_backupThread.join();
        }
#endif
        g_backupStarted.store(false);
    }
}

static void backupWorkerFunc(void* arg) {
    (void)arg;
    g_backupRunning.store(true);
    g_backupScheduled.store(false);
    g_backupState.store(BackupState::Running);
    switchu::FileLog::log("[backup] deferred backup worker started");

    for (int i = 0; i < 50; ++i) {
        if (g_cancelRequested.load()) {
            g_backupRunning.store(false);
            g_backupState.store(BackupState::Cancelled);
            switchu::FileLog::log("[backup] deferred worker cancelled before run");
            return;
        }
        sleepMs(10);
    }

    bool cancelled = false;
    const bool ok = executeRoutineBackup(&cancelled);
    if (!ok && !cancelled) {
        ++g_backupRetryCount;
    }

    g_backupRunning.store(false);
    switchu::FileLog::log("[backup] deferred backup worker finished (ok=%d, state=%d)",
                          ok ? 1 : 0, static_cast<int>(g_backupState.load()));
}

} // namespace

ConfigStatus validateConfigFile(const std::string& path) {
    struct stat info {};
    if (stat(path.c_str(), &info) != 0) {
        return ConfigStatus::Missing;
    }
    if (!S_ISREG(info.st_mode)) {
        return ConfigStatus::Unreadable;
    }
    if (info.st_size == 0) {
        return ConfigStatus::Empty;
    }
    if (info.st_size < 0 || info.st_size > kMaxConfigSizeBytes) {
        return ConfigStatus::Malformed;
    }

    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        return ConfigStatus::Unreadable;
    }

    std::vector<char> buffer(static_cast<std::size_t>(info.st_size));
    const std::size_t readBytes = std::fread(buffer.data(), 1, buffer.size(), f);
    const bool readError = std::ferror(f);
    std::fclose(f);

    if (readError || readBytes != buffer.size()) {
        return ConfigStatus::Unreadable;
    }

    JsonValidator validator(buffer.data(), buffer.size());
    if (!validator.validateObjectRoot()) {
        return ConfigStatus::Malformed;
    }

    return ConfigStatus::Valid;
}

const char* configStatusToString(ConfigStatus status) {
    switch (status) {
        case ConfigStatus::Valid: return "valid";
        case ConfigStatus::Missing: return "missing";
        case ConfigStatus::Empty: return "empty";
        case ConfigStatus::Malformed: return "malformed";
        case ConfigStatus::Unreadable: return "unreadable";
    }
    return "unknown";
}

bool resolveInterruptedFile(const std::string& targetPath) {
    const std::string part = targetPath + kPartSuffix;
    const std::string bak = targetPath + kBakSuffix;

    const bool targetExists = exists(targetPath);
    const bool bakExists = exists(bak);
    const bool partExists = exists(part);

    if (targetExists) {
        if (endsWith(targetPath.c_str(), kConfigFile)) {
            ConfigStatus targetSt = validateConfigFile(targetPath);
            if (targetSt != ConfigStatus::Valid && bakExists) {
                ConfigStatus bakSt = validateConfigFile(bak);
                if (bakSt == ConfigStatus::Valid) {
                    std::string malformed = targetPath + ".malformed";
                    std::remove(malformed.c_str());
                    std::rename(targetPath.c_str(), malformed.c_str());
                    if (std::rename(bak.c_str(), targetPath.c_str()) == 0) {
                        switchu::FileLog::log("[backup] recovered %s from orphan .bak", targetPath.c_str());
                        if (partExists) std::remove(part.c_str());
                        return true;
                    } else {
                        // Recovery rename failed; roll the malformed name back
                        // and preserve .bak intact on disk so next boot retries.
                        std::rename(malformed.c_str(), targetPath.c_str());
                        switchu::FileLog::log("[backup] recovery rename %s -> %s failed; rolled back",
                                              bak.c_str(), targetPath.c_str());
                        return false;
                    }
                }
            }
        }
        if (exists(targetPath) && exists(bak)) std::remove(bak.c_str());
        if (partExists) std::remove(part.c_str());
        return true;
    }

    if (bakExists) {
        if (std::rename(bak.c_str(), targetPath.c_str()) == 0) {
            switchu::FileLog::log("[backup] recovered missing %s from orphan .bak", targetPath.c_str());
            if (partExists) std::remove(part.c_str());
            return true;
        } else {
            Stats dummy;
            if (copyFile(bak, targetPath, dummy)) {
                std::remove(bak.c_str());
                if (partExists) std::remove(part.c_str());
                return true;
            }
        }
    }

    if (partExists) {
        std::remove(part.c_str());
    }

    return false;
}

void recoverInterruptedDirectory(const std::string& dirPath) {
    DIR* dir = opendir(dirPath.c_str());
    if (!dir) return;

    std::vector<std::string> subdirs;
    std::vector<std::pair<std::string, std::string>> baksToRecover;
    std::vector<std::string> partsToRemove;

    while (const dirent* entry = readdir(dir)) {
        const char* name = entry->d_name;
        if (std::strcmp(name, ".") == 0 || std::strcmp(name, "..") == 0) continue;

        const std::string full = dirPath + "/" + name;
        struct stat st {};
        if (stat(full.c_str(), &st) != 0) continue;

        if (S_ISDIR(st.st_mode)) {
            subdirs.push_back(full);
        } else if (S_ISREG(st.st_mode)) {
            if (endsWith(name, kBakSuffix)) {
                std::string target = full.substr(0, full.length() - std::strlen(kBakSuffix));
                baksToRecover.emplace_back(full, target);
            } else if (endsWith(name, kPartSuffix)) {
                partsToRemove.push_back(full);
            }
        }
    }
    closedir(dir);

    for (const auto& pair : baksToRecover) {
        const std::string& bak = pair.first;
        const std::string& target = pair.second;
        if (!exists(target)) {
            if (std::rename(bak.c_str(), target.c_str()) == 0) {
                switchu::FileLog::log("[backup] recovered orphan %s -> %s", bak.c_str(), target.c_str());
            } else {
                switchu::FileLog::log("[backup] failed recovering orphan %s -> %s", bak.c_str(), target.c_str());
            }
        } else {
            std::remove(bak.c_str());
        }
    }

    for (const auto& part : partsToRemove) {
        std::remove(part.c_str());
    }

    for (const auto& subdir : subdirs) {
        recoverInterruptedDirectory(subdir);
    }
}

void setCustomRootsForTesting(const char* configRoot, const char* backupRoot, const char* legacyRoot) {
    g_customConfigRoot = configRoot ? configRoot : "";
    g_customBackupRoot = backupRoot ? backupRoot : "";
    g_customLegacyBackupRoot = legacyRoot ? legacyRoot : "";
}

void resetRootsForTesting() {
    stopDeferredBackup();
    g_customConfigRoot.clear();
    g_customBackupRoot.clear();
    g_customLegacyBackupRoot.clear();
    g_backupScheduled.store(false);
    g_backupCompleted.store(false);
    g_backupRunning.store(false);
    g_backupStarted.store(false);
    g_cancelRequested.store(false);
    g_pauseRequested.store(false);
    g_gameForegroundPaused.store(false);
    g_backupState.store(BackupState::Idle);
    g_backupRetryCount.store(0);
    g_pausePredicate.store(nullptr);
    test_hooks::resetFaults();
}

PreflightResult preflightAndRestoreIfNeeded() {
#ifdef __SWITCH__
    const u64 start = armGetSystemTick();
#else
    const auto start = std::chrono::steady_clock::now();
#endif
    PreflightResult res;
    const std::string cfgRoot = getConfigRoot();
    const std::string cfgParent = getConfigParent();
    const std::string configFile = cfgRoot + "/" + kConfigFile;

    // Resolve any interrupted state on config.json first
    resolveInterruptedFile(configFile);

    res.configStatus = validateConfigFile(configFile);
    res.hadConfig = (res.configStatus == ConfigStatus::Valid);

    if (res.hadConfig) {
        // Fast path: config is present and valid JSON object. Defer routine backup.
        res.status = PreflightStatus::NormalValid;
#ifdef __SWITCH__
        res.elapsedUs = armTicksToNs(armGetSystemTick() - start) / 1'000ULL;
#else
        res.elapsedUs = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - start).count();
#endif
        return res;
    }

    // Config is missing, empty, malformed, or unreadable.
    // If malformed, preserve original file as diagnostic evidence before any restoration.
    if (res.configStatus == ConfigStatus::Malformed) {
        const std::string malformedDest = cfgRoot + "/" + kConfigFile + ".malformed";
        std::remove(malformedDest.c_str());
        std::rename(configFile.c_str(), malformedDest.c_str());
        switchu::FileLog::log("[backup] preserved malformed config.json as %s", malformedDest.c_str());
    }

    // Inspect primary and legacy backups
    std::string backupRoot = getBackupRoot();
    std::string backupFile = backupRoot + "/" + kConfigFile;

    resolveInterruptedFile(backupFile);
    recoverInterruptedDirectory(backupRoot);

    ConfigStatus bakStatus = validateConfigFile(backupFile);
    bool haveBackup = (bakStatus == ConfigStatus::Valid);
    ConfigStatus legStatus = ConfigStatus::Missing;

    if (!haveBackup) {
        const std::string legacyRoot = getLegacyBackupRoot();
        const std::string legacyFile = legacyRoot + "/" + kConfigFile;
        resolveInterruptedFile(legacyFile);
        recoverInterruptedDirectory(legacyRoot);

        legStatus = validateConfigFile(legacyFile);
        if (legStatus == ConfigStatus::Valid) {
            backupRoot = legacyRoot;
            backupFile = legacyFile;
            haveBackup = true;
        }
    }

    if (!haveBackup) {
        const bool completelyAbsentBackup =
            (bakStatus == ConfigStatus::Missing && legStatus == ConfigStatus::Missing);

        if (res.configStatus == ConfigStatus::Missing && completelyAbsentBackup) {
            // First clean installation: no config and no backup on disk anywhere
            res.status = PreflightStatus::CleanInstall;
            res.restorationFailed = false;
            switchu::FileLog::log("[backup] first installation: no configuration and no backup yet");
        } else {
            // Config missing or invalid, and backup is either malformed, unreadable, or missing while config was malformed
            res.status = PreflightStatus::RestorationFailed;
            res.restorationFailed = true;
            switchu::FileLog::log("[backup] recovery failed: config is %s, backup is %s",
                                  configStatusToString(res.configStatus),
                                  configStatusToString(bakStatus));
        }
#ifdef __SWITCH__
        res.elapsedUs = armTicksToNs(armGetSystemTick() - start) / 1'000ULL;
#else
        res.elapsedUs = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - start).count();
#endif
        return res;
    }

    // Synchronous restoration from verified valid backup
    switchu::FileLog::log("[backup] configuration %s; restoring from %s",
                          configStatusToString(res.configStatus), backupRoot.c_str());
    ensureDirectory(cfgParent);
    Stats stats;
    mirror(backupRoot, cfgRoot, "", stats, true);
    if (stats.failed == 0) {
        copyConfigFileLast(backupRoot, cfgRoot, stats);
    }

    res.copied = stats.copied;
    res.unchanged = stats.unchanged;
    res.failed = stats.failed;
    res.bytes = stats.bytes;

    if (stats.failed == 0 && validateConfigFile(configFile) == ConfigStatus::Valid) {
        res.status = PreflightStatus::RestoredSuccessfully;
        res.restored = true;
        res.restorationFailed = false;
        if (res.copied > 0) {
            switchu::commitSdCard("config restore");
        }
    } else {
        res.status = PreflightStatus::RestorationFailed;
        res.restored = false;
        res.restorationFailed = true;
        switchu::FileLog::log("[backup] restore incomplete; %s held back so next boot retries", kConfigFile);
    }

#ifdef __SWITCH__
    res.elapsedUs = armTicksToNs(armGetSystemTick() - start) / 1'000ULL;
#else
    res.elapsedUs = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - start).count();
#endif
    switchu::FileLog::log("[backup] restored: copied=%u (%llu bytes) unchanged=%u failed=%u in %llu ms",
                          res.copied, res.bytes, res.unchanged, res.failed,
                          static_cast<unsigned long long>(res.elapsedUs / 1000ULL));
    return res;
}

bool executeRoutineBackup(bool* wasCancelled) {
#ifdef __SWITCH__
    const u64 start = armGetSystemTick();
#else
    const auto start = std::chrono::steady_clock::now();
#endif
    const std::string cfgRoot = getConfigRoot();
    const std::string bakRoot = getBackupRoot();
    const std::string bakParent = getBackupParent();

    // Verify source config.json before initiating backup: never overwrite known-good backup with malformed config
    const std::string configFile = cfgRoot + "/" + kConfigFile;
    resolveInterruptedFile(configFile);
    ConfigStatus cfgStatus = validateConfigFile(configFile);
    if (cfgStatus != ConfigStatus::Valid) {
        switchu::FileLog::log("[backup] aborting backup: source %s is %s, refusing to overwrite backup",
                              configFile.c_str(), configStatusToString(cfgStatus));
        g_backupState.store(BackupState::Failed);
        g_backupCompleted.store(false);
        if (wasCancelled) *wasCancelled = false;
        return false;
    }

    ensureDirectory(bakParent);
    recoverInterruptedDirectory(bakRoot);

    Stats stats;
    mirror(cfgRoot, bakRoot, "", stats, false);

    if (wasCancelled) {
        *wasCancelled = g_cancelRequested.load();
    }

    if (g_cancelRequested.load()) {
        g_backupState.store(BackupState::Cancelled);
        g_backupCompleted.store(false);
        switchu::FileLog::log("[backup] deferred backup cancelled");
        return false;
    }

    if (stats.failed == 0) {
        copyConfigFileLast(cfgRoot, bakRoot, stats);
    }

    if (stats.failed > 0) {
        g_backupState.store(BackupState::Failed);
        g_backupCompleted.store(false);
        switchu::FileLog::log("[backup] routine backup finished with %u failures", stats.failed);
        return false;
    }

    bool commitOk = true;
    if (stats.copied > 0) {
        if (test_hooks::g_faults.failSdCommit || !switchu::commitSdCard("config backup")) {
            commitOk = false;
            switchu::FileLog::log("[backup] SD commit failed after routine backup");
            ++stats.failed;
        }
    }

    if (!commitOk) {
        g_backupState.store(BackupState::Failed);
        g_backupCompleted.store(false);
        return false;
    }

#ifdef __SWITCH__
    const u64 elapsedMs = armTicksToNs(armGetSystemTick() - start) / 1'000'000ULL;
#else
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();
#endif
    switchu::FileLog::log("[backup] backed up: copied=%u (%llu bytes) unchanged=%u failed=%u in %llu ms",
                          stats.copied, stats.bytes, stats.unchanged, stats.failed,
                          static_cast<unsigned long long>(elapsedMs));

    g_backupState.store(BackupState::Success);
    g_backupCompleted.store(true);
    return true;
}

void scheduleDeferredBackup() {
    std::lock_guard<std::mutex> lock(g_workerMutex);
    cleanupCompletedThreadLocked();

    if (g_backupScheduled.load() || g_backupCompleted.load() || g_backupRunning.load())
        return;

    if (g_backupRetryCount >= kMaxBackupRetries) {
        switchu::FileLog::log("[backup] max retries reached (%u), skipping backup schedule", kMaxBackupRetries);
        return;
    }

    g_backupScheduled.store(true);
    g_backupRunning.store(true);
    g_backupStarted.store(true);
    g_cancelRequested.store(false);
    g_backupState.store(BackupState::Running);

#ifdef __SWITCH__
    Result rc = threadCreate(&g_backupThread, backupWorkerFunc, nullptr,
                             g_backupThreadStack, sizeof(g_backupThreadStack),
                             0x3C, -2);
    if (R_FAILED(rc)) {
        switchu::FileLog::log("[backup] threadCreate FAIL: 0x%X", rc);
        g_backupScheduled.store(false);
        g_backupRunning.store(false);
        g_backupStarted.store(false);
        g_backupState.store(BackupState::Failed);
        return;
    }
    rc = threadStart(&g_backupThread);
    if (R_FAILED(rc)) {
        switchu::FileLog::log("[backup] threadStart FAIL: 0x%X", rc);
        threadClose(&g_backupThread);
        g_backupScheduled.store(false);
        g_backupRunning.store(false);
        g_backupStarted.store(false);
        g_backupState.store(BackupState::Failed);
        return;
    }
#else
    g_backupThread = std::thread([]() {
        backupWorkerFunc(nullptr);
    });
#endif
}

void setPausePredicate(PausePredicate predicate) {
    g_pausePredicate.store(predicate);
}

void setGameForegroundPaused(bool paused) {
    g_gameForegroundPaused.store(paused);
}

void pauseDeferredBackup() {
    g_pauseRequested.store(true);
}

void resumeDeferredBackup() {
    g_pauseRequested.store(false);
}

void stopDeferredBackup() {
    g_cancelRequested.store(true);
    std::lock_guard<std::mutex> lock(g_workerMutex);
    if (!g_backupStarted.load()) {
        g_backupScheduled.store(false);
        return;
    }

#ifdef __SWITCH__
    threadWaitForExit(&g_backupThread);
    threadClose(&g_backupThread);
#else
    if (g_backupThread.joinable()) {
        g_backupThread.join();
    }
#endif
    g_backupStarted.store(false);
    g_backupRunning.store(false);
    g_backupScheduled.store(false);
    g_backupState.store(BackupState::Cancelled);
}

BackupState getBackupState() {
    return g_backupState.load();
}

bool isBackupCompleted() {
    return g_backupCompleted.load();
}

unsigned getBackupRetryCount() {
    return g_backupRetryCount.load();
}

void setBackupRetryCountForTesting(unsigned count) {
    g_backupRetryCount.store(count);
}

void restoreOrBackUp() {
    auto pre = preflightAndRestoreIfNeeded();
    if (!pre.restored && pre.hadConfig) {
        executeRoutineBackup();
    }
}

} // namespace switchu::daemon::config_backup
