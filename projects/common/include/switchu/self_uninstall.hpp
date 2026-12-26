#pragma once
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <sys/stat.h>

#include <switchu/sha256.hpp>

namespace switchu::self_uninstall {

inline constexpr const char* kDefaultRoot = "sdmc:";

inline std::string joinRoot(const std::string& root, const std::string& rel) {
    if (root.empty()) return rel;
    if (root.back() == '/' || (!rel.empty() && rel.front() == '/'))
        return root + rel;
    return root + "/" + rel;
}

// Relative path declarations
inline constexpr const char* kRelDirectory = "config/OmniLaunch/uninstall";
inline constexpr const char* kRelRequest = "config/OmniLaunch/uninstall/request";
inline constexpr const char* kRelRequestTemporary = "config/OmniLaunch/uninstall/request.tmp";
// Journal placed inside cleanup authority so it survives config purge across retries
inline constexpr const char* kRelJournal = "atmosphere/contents/0100000000001000/uninstall.journal";
inline constexpr const char* kRelResidualReport = "OmniLaunch-uninstall-residual.txt";
inline constexpr char kJournalMagic[] = "OmniLaunch uninstall journal v1\n";
// v2 binds the journal to one installation; v1 only carried a build id, which is
// not an identity, so a v1 journal is adjudicated inert instead of resumed.
inline constexpr char kJournalMagicV2[] = "OmniLaunch uninstall journal v2\n";
// v3 adds the reinstall boundary: the nonce of the request the transaction was
// adopted from, and a bit mask of the owned archive paths the daemon deleted and
// verified absent. A v2 journal cannot prove either, so it is inert.
inline constexpr char kJournalMagicV3[] = "OmniLaunch uninstall journal v3\n";

// The v1 request is a fixed body any card can hold, so it can be replayed by an
// old version and says nothing about which installation asked. v2 carries the
// identity of the installation that asked for removal. v3 also carries a nonce
// drawn for each confirmation, which is what tells a fresh request from the
// leftover of a transaction that already consumed one (remove-then-reinstall).
inline constexpr char kRequestContents[] = "OmniLaunch self-uninstall request v1\n";
inline constexpr char kRequestHeaderV2[] = "OmniLaunch self-uninstall request v2\n";
inline constexpr char kRequestHeaderV3[] = "OmniLaunch self-uninstall request v3\n";
inline constexpr const char* kBrkPrefix = "brk=";
inline constexpr const char* kNoncePrefix = "nonce=";

// Recognition of old state. A v2 request is preserved as a diagnostic, never as
// authority: it cannot prove it was not already adopted by a journal.
enum class RequestVersion { None, V2, V3 };

// State that was adjudicated inert is moved aside, never deleted, so the
// diagnostic survives and no version can read it as an active marker again.
inline constexpr const char* kRelJournalStale = "atmosphere/contents/0100000000001000/uninstall.journal.stale";
inline constexpr const char* kRelRequestUnresolved = "config/OmniLaunch/uninstall/request.unresolved";

// The daemon override binary is the installation identity: every request and
// journal records the size, SHA-256 and modification time of exactly this file.
// It is chosen because it survives every attempt — the purge keeps the cleanup
// authority until the terminal step — so a retry can still prove which
// installation the transaction belongs to, while any reinstall, overlay or
// downgrade changes at least one of the three values.
inline constexpr const char* kRelIdentity = "atmosphere/contents/0100000000001000/exefs.nsp";
inline constexpr const char* kIdentityFile = "sdmc:/atmosphere/contents/0100000000001000/exefs.nsp";
// Written once a retired-asset sweep has completed, so a boot does not re-hash
// the same surviving user files forever. A config purge removes it with the rest.
inline constexpr const char* kRelObsoleteMarker = "config/OmniLaunch/state/obsolete-cleanup";

// Target relative paths for complete self-uninstall:
// 1. Atmosphère overrides
inline constexpr const char* kRelOverrideDirectory = "atmosphere/contents/0100000000001000";
inline constexpr const char* kRelNotifierDirectory = "atmosphere/contents/0100000000001E00";

// 2. Executables & packages
inline constexpr const char* kRelUltrahandPackageDirectory = "switch/.packages/OmniLaunch";
inline constexpr const char* kRelMenuDirectory = "switch/OmniLaunch";
inline constexpr const char* kRelMenuNro = "switch/OmniLaunch.nro";
inline constexpr const char* kRelLoaderDirectory = "switch/OmniLaunch-Loader";
inline constexpr const char* kRelLoaderStandaloneNro = "switch/OmniLaunch-Loader.nro";
inline constexpr const char* kRelManagerDirectory = "switch/OmniLaunch-Manager";
inline constexpr const char* kRelManagerNro = "switch/OmniLaunch-Manager.nro";
inline constexpr const char* kRelManagerBootLog = "manager_boot.txt";

// 3. Configurations & Backups
inline constexpr const char* kRelConfigDirectory = "config/OmniLaunch";
inline constexpr const char* kRelBackupDirectory = "backup/OmniLaunch";

// 4. Legacy SwitchU paths
inline constexpr const char* kRelLegacyMenuDirectory = "switch/SwitchU";
inline constexpr const char* kRelLegacyMenuNro = "switch/SwitchU.nro";
inline constexpr const char* kRelLegacyLoaderDirectory = "switch/SwitchU-Loader";
inline constexpr const char* kRelLegacyLoaderNro = "switch/SwitchU-Loader.nro";
inline constexpr const char* kRelLegacyManagerDirectory = "switch/SwitchU-Manager";
inline constexpr const char* kRelLegacyManagerNro = "switch/SwitchU-Manager.nro";
inline constexpr const char* kRelLegacyUltrahandPackageDirectory = "switch/.packages/SwitchU";
inline constexpr const char* kRelLegacyConfigDirectory = "config/SwitchU";
inline constexpr const char* kRelLegacyBackupDirectory = "backup/SwitchU";

// 5. Homebrew launcher restoration
inline constexpr const char* kRelHbmenu = "hbmenu.nro";
inline constexpr const char* kRelHbmenuBackup = "hbmenu.nro.omnilaunch-original";
inline constexpr const char* kRelHbmenuParked = "hbmenu.nro.omnilaunch-loader";
inline constexpr const char* kRelLoaderNro = "switch/OmniLaunch/bin/loader.nro";
inline constexpr const char* kRelStandaloneLoaderNro = "switch/OmniLaunch-Loader/OmniLaunch-Loader.nro";

// --- Reinstall boundary (journal v3) ---------------------------------------
//
// Ordered plan of the paths the release archive restores verbatim and that no
// remaining component recreates by itself. The journal records, bit by bit, the
// entries this daemon deleted and verified absent; if one of them exists again
// the card was written again after the transaction deleted it, which is exactly
// what a reinstall of the same archive looks like -- the zip carries a fixed
// timestamp, so bytes and mtime match as well.
//
// Only paths the archive really carries are listed: the 1.4.1 zip holds
// atmosphere/contents/0100000000001E00 (notifier), switch/OmniLaunch,
// switch/OmniLaunch-Loader and switch/OmniLaunch-Manager. switch/OmniLaunch.nro,
// switch/OmniLaunch-Loader.nro, switch/OmniLaunch-Manager.nro and
// switch/.packages/OmniLaunch are deleted too, but no archive restores them, so
// their reappearance proves nothing.
//
// Deliberately absent as well: config/OmniLaunch and backup/OmniLaunch (the
// daemon's own log and the config preflight recreate them on the next boot),
// manager_boot.txt (the Manager rewrites it whenever it runs) and the legacy
// SwitchU paths (not in a 1.4.1 archive). All of them are still deleted; they
// just do not decide the boundary.
inline constexpr const char* kBoundaryPlan[] = {
    kRelNotifierDirectory,
    kRelLoaderDirectory,
    kRelManagerDirectory,
    kRelMenuDirectory,
};
inline constexpr std::size_t kBoundaryPlanCount = sizeof(kBoundaryPlan) / sizeof(kBoundaryPlan[0]);
static_assert(kBoundaryPlanCount <= 8, "the journal records the plan as one byte");
// Names the plan in the journal: changing the list needs a new version, so a
// journal written under v1 is never reinterpreted against a different order.
inline constexpr const char* kBoundaryPlanVersion = "v1";

// Standard canonical sdmc: absolute paths
inline constexpr const char* kDirectory = "sdmc:/config/OmniLaunch/uninstall";
inline constexpr const char* kRequest = "sdmc:/config/OmniLaunch/uninstall/request";
inline constexpr const char* kRequestTemporary = "sdmc:/config/OmniLaunch/uninstall/request.tmp";
inline constexpr const char* kJournal = "sdmc:/atmosphere/contents/0100000000001000/uninstall.journal";
inline constexpr const char* kResidualReport = "sdmc:/OmniLaunch-uninstall-residual.txt";

inline constexpr const char* kOverrideDirectory = "sdmc:/atmosphere/contents/0100000000001000";
inline constexpr const char* kNotifierDirectory = "sdmc:/atmosphere/contents/0100000000001E00";
inline constexpr const char* kUltrahandPackageDirectory = "sdmc:/switch/.packages/OmniLaunch";
inline constexpr const char* kLegacyUltrahandPackageDirectory = "sdmc:/switch/.packages/SwitchU";
inline constexpr const char* kMenuDirectory = "sdmc:/switch/OmniLaunch";
inline constexpr const char* kLegacyMenuDirectory = "sdmc:/switch/SwitchU";
inline constexpr const char* kMenuNro = "sdmc:/switch/OmniLaunch.nro";
inline constexpr const char* kLegacyMenuNro = "sdmc:/switch/SwitchU.nro";
inline constexpr const char* kLoaderDirectory = "sdmc:/switch/OmniLaunch-Loader";
inline constexpr const char* kLegacyLoaderDirectory = "sdmc:/switch/SwitchU-Loader";
inline constexpr const char* kLoaderStandaloneNro = "sdmc:/switch/OmniLaunch-Loader.nro";
inline constexpr const char* kLegacyLoaderNro = "sdmc:/switch/SwitchU-Loader.nro";
inline constexpr const char* kManagerDirectory = "sdmc:/switch/OmniLaunch-Manager";
inline constexpr const char* kLegacyManagerDirectory = "sdmc:/switch/SwitchU-Manager";
inline constexpr const char* kManagerNro = "sdmc:/switch/OmniLaunch-Manager.nro";
inline constexpr const char* kLegacyManagerNro = "sdmc:/switch/SwitchU-Manager.nro";
inline constexpr const char* kManagerBootLog = "sdmc:/manager_boot.txt";
inline constexpr const char* kConfigDirectory = "sdmc:/config/OmniLaunch";
inline constexpr const char* kLegacyConfigDirectory = "sdmc:/config/SwitchU";
inline constexpr const char* kBackupDirectory = "sdmc:/backup/OmniLaunch";
inline constexpr const char* kLegacyBackupDirectory = "sdmc:/backup/SwitchU";

inline constexpr const char* kHbmenu = "sdmc:/hbmenu.nro";
inline constexpr const char* kHbmenuBackup = "sdmc:/hbmenu.nro.omnilaunch-original";
inline constexpr const char* kHbmenuParked = "sdmc:/hbmenu.nro.omnilaunch-loader";
inline constexpr const char* kLoaderNro = "sdmc:/switch/OmniLaunch/bin/loader.nro";
inline constexpr const char* kStandaloneLoaderNro = "sdmc:/switch/OmniLaunch-Loader/OmniLaunch-Loader.nro";

inline constexpr const char* kJournalStale = "sdmc:/atmosphere/contents/0100000000001000/uninstall.journal.stale";
inline constexpr const char* kRequestUnresolved = "sdmc:/config/OmniLaunch/uninstall/request.unresolved";
inline constexpr const char* kObsoleteMarker = "sdmc:/config/OmniLaunch/state/obsolete-cleanup";

// One installation, as far as removal is concerned. valid() is the only
// admission test: a partial identity is never authority.
struct Identity {
    std::uint64_t size = 0;
    std::string sha256;
    std::int64_t mtime = 0;
    // Identity is the exact bytes. The timestamp is carried for diagnostics only:
    // it must never decide equality, because the menu and the daemon can read it
    // through different services (fsdev derives st_mtime from the time service
    // the daemon closes), and a genuine request would then look foreign.
    bool valid() const { return size != 0 && sha256.size() == 64; }
    bool operator==(const Identity& other) const {
        return size == other.size && sha256 == other.sha256;
    }
    std::string text() const { return std::to_string(size) + " " + sha256 + " " + std::to_string(mtime); }
};

inline bool parseIdentity(const std::string& text, Identity& out) {
    const std::size_t first = text.find(' ');
    if (first == std::string::npos) return false;
    const std::size_t second = text.find(' ', first + 1);
    if (second == std::string::npos) return false;
    if (text.find(' ', second + 1) != std::string::npos) return false;
    const std::string sizeText = text.substr(0, first);
    const std::string hashText = text.substr(first + 1, second - first - 1);
    const std::string mtimeText = text.substr(second + 1);
    if (sizeText.empty() || hashText.size() != 64 || mtimeText.empty()) return false;
    for (char c : sizeText) { if (c < '0' || c > '9') return false; }
    for (char c : hashText) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) return false;
    }
    for (char c : mtimeText) { if (!((c >= '0' && c <= '9') || c == '-')) return false; }
    Identity parsed{};
    parsed.size = static_cast<std::uint64_t>(std::strtoull(sizeText.c_str(), nullptr, 10));
    parsed.sha256 = hashText;
    for (auto& c : parsed.sha256) { if (c >= 'A' && c <= 'F') c = static_cast<char>(c + 32); }
    parsed.mtime = static_cast<std::int64_t>(std::strtoll(mtimeText.c_str(), nullptr, 10));
    if (!parsed.valid()) return false;
    out = parsed;
    return true;
}

// Diagnostic only: a missing or unreadable timestamp never invalidates identity.
inline void fileTimestamp(const std::string& path, std::int64_t& out) {
    struct stat info {};
    out = (stat(path.c_str(), &info) == 0) ? static_cast<std::int64_t>(info.st_mtime) : 0;
}

// Reads the identity of the file at `path`, or fails when it is missing, not a
// regular file or unreadable: an unreadable binary proves no ownership.
inline bool readIdentity(const std::string& path, Identity& out) {
    struct stat info {};
    if (stat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode)) return false;
    std::string digest;
    std::uint64_t size = 0;
    if (!switchu::sha256::fileDigest(path, &digest, &size)) return false;
    std::int64_t stamp = 0;
    fileTimestamp(path, stamp);
    Identity read{};
    read.size = size;
    read.sha256 = digest;
    read.mtime = stamp;
    if (!read.valid()) return false;
    out = read;
    return true;
}

inline bool isLowerHexText(const std::string& text, std::size_t length) {
    if (text.size() != length) return false;
    for (char c : text) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

#if defined(__SWITCH__)
// libnx; <switch.h> declares the same function. Repeated here at namespace scope
// so this header stays usable in a translation unit that has not included it (a
// linkage specification inside a function body is ill-formed).
extern "C" void randomGet(void* buf, std::size_t len);
#endif

// A nonce for one removal confirmation: 32 hex characters from 16 random bytes.
//
// The menu draws a new one every time the player confirms, and the daemon records
// the one it adopted. That is what distinguishes a fresh confirmation from the
// request a transaction already consumed when its removal failed: the two bodies
// would otherwise be identical, and an identical reinstall reproduces them both.
inline std::string makeRequestNonce() {
    std::uint8_t bytes[16]{};
#if defined(__SWITCH__)
    randomGet(bytes, sizeof(bytes));
#else
    // Host fixtures only need distinct nonces across boots and restarts of the
    // suite; unpredictability is the console's concern, not theirs.
    static std::uint64_t seed = 0x9E3779B97F4A7C15ull;
    seed ^= static_cast<std::uint64_t>(std::time(nullptr)) << 17;
    for (auto& byte : bytes) {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        byte = static_cast<std::uint8_t>(seed >> 33);
    }
#endif
    return switchu::sha256::dataHex(bytes, sizeof(bytes)).substr(0, 32);
}

inline std::string requestBody(const Identity& identity, const std::string& nonce) {
    return std::string(kRequestHeaderV3) + kNoncePrefix + nonce + "\n" +
           kBrkPrefix + identity.text() + "\n";
}

// The pre-nonce body, kept so a fixture (and a diagnostic) can reproduce what an
// unpublished v2 candidate left on a card. It is never authority.
inline std::string requestBodyV2(const Identity& identity) {
    return std::string(kRequestHeaderV2) + kBrkPrefix + identity.text() + "\n";
}

// Accepts exactly the v3 body: header, one nonce line, one brk line.
inline bool parseRequestBodyV3(const std::string& body, Identity& out, std::string& nonce) {
    const std::string header = kRequestHeaderV3;
    if (body.size() <= header.size() || body.compare(0, header.size(), header) != 0) return false;
    std::string rest = body.substr(header.size());
    if (rest.size() <= std::strlen(kNoncePrefix) + 1) return false;
    if (rest.compare(0, std::strlen(kNoncePrefix), kNoncePrefix) != 0) return false;
    const std::size_t nonceEnd = rest.find('\n');
    if (nonceEnd == std::string::npos) return false;
    const std::string value = rest.substr(std::strlen(kNoncePrefix), nonceEnd - std::strlen(kNoncePrefix));
    if (!isLowerHexText(value, 32)) return false;
    rest = rest.substr(nonceEnd + 1);
    if (rest.size() <= std::strlen(kBrkPrefix) + 1) return false;
    if (rest.compare(0, std::strlen(kBrkPrefix), kBrkPrefix) != 0) return false;
    if (rest.back() != '\n') return false;
    const std::string identityText = rest.substr(std::strlen(kBrkPrefix), rest.size() - std::strlen(kBrkPrefix) - 1);
    if (identityText.find('\n') != std::string::npos) return false;
    Identity parsed{};
    if (!parseIdentity(identityText, parsed)) return false;
    out = parsed;
    nonce = value;
    return true;
}

// Accepts exactly the v2 body. Anything else is not a v2 request; the caller
// decides separately whether it is a legacy marker.
inline bool parseRequestBodyV2(const std::string& body, Identity& out) {
    const std::string header = kRequestHeaderV2;
    if (body.size() <= header.size() || body.compare(0, header.size(), header) != 0) return false;
    const std::string rest = body.substr(header.size());
    if (rest.size() <= std::strlen(kBrkPrefix) + 1) return false;
    if (rest.compare(0, std::strlen(kBrkPrefix), kBrkPrefix) != 0) return false;
    if (rest.back() != '\n') return false;
    const std::string value = rest.substr(std::strlen(kBrkPrefix), rest.size() - std::strlen(kBrkPrefix) - 1);
    if (value.find('\n') != std::string::npos) return false;
    Identity parsed{};
    if (!parseIdentity(value, parsed)) return false;
    out = parsed;
    return true;
}

// Which shape a request body has. Only V3 can carry authority.
inline RequestVersion classifyRequestBody(const std::string& body, Identity& identity, std::string& nonce) {
    if (parseRequestBodyV3(body, identity, nonce)) return RequestVersion::V3;
    Identity legacy{};
    if (parseRequestBodyV2(body, legacy)) {
        identity = legacy;
        nonce.clear();
        return RequestVersion::V2;
    }
    nonce.clear();
    return RequestVersion::None;
}

} // namespace switchu::self_uninstall
