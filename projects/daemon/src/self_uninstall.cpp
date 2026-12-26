#include "self_uninstall.hpp"

#include <switchu/file_log.hpp>
#include <switchu/fs_remove.hpp>
#include <switchu/nro_identity.hpp>
#include <switchu/sd_commit.hpp>
#include <switchu/self_uninstall.hpp>
#include <switchu/sha256.hpp>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <vector>

#if defined(__SWITCH__)
#include <switch.h>
#endif

namespace switchu::daemon::self_uninstall {
namespace {

using namespace switchu::self_uninstall;

constexpr int kMaxAttempts = 3;
constexpr std::size_t kMaxRequestBytes = 4096;

// Legacy sources whose start-up migration renames them into a boundary plan
// entry. The migration runs before applyStagedRequest on every boot, so while
// such a source is still on the card the destination it would recreate is not
// safe to delete: the next boot would rename the source into the recorded path
// and the boundary would read a reinstall of an installation whose menu this
// attempt may already have removed. The pair is therefore a precondition, not a
// retry: the entry is skipped while the source exists.
//
// Exactly one pair today. The daemon (main.cpp:209) and the menu (main.cpp:222)
// both migrate switch/SwitchU into switch/OmniLaunch (plan bit 3). The config
// pair (config/SwitchU -> config/OmniLaunch) is not a plan entry, and the legacy
// Loader and Manager folders have no directory migration into a plan entry:
// removeLegacyManager only deletes an empty legacy folder once the new Manager is
// already installed, and never creates the destination.
const char* legacySourceForBoundary(std::size_t index) {
    struct Pair {
        const char* destination;
        const char* legacySource;
    };
    static const Pair kPairs[] = {
        { kRelMenuDirectory, kRelLegacyMenuDirectory },
    };
    for (const auto& pair : kPairs) {
        if (std::strcmp(kBoundaryPlan[index], pair.destination) == 0) return pair.legacySource;
    }
    return nullptr;
}

bool inspectRegularFile(const char* path, bool& exists) {
    struct stat info {};
    #if defined(_WIN32)
    if (stat(path, &info) != 0) {
    #else
    if (lstat(path, &info) != 0) {
    #endif
        // Only ENOENT means absent. Any other error (EIO, ENOTDIR, ...) leaves
        // the path unverified, so it is reported as existing and the caller
        // treats it as unreadable, never as a path that is safely gone.
        exists = (errno != ENOENT);
        return false;
    }
    exists = true;
    return S_ISREG(info.st_mode);
}

bool readWholeFile(const std::string& path, std::string& out) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::string body;
    char buffer[512];
    bool ok = true;
    for (;;) {
        const std::size_t n = std::fread(buffer, 1, sizeof(buffer), f);
        if (n == 0) break;
        body.append(buffer, n);
        if (body.size() > kMaxRequestBytes) { ok = false; break; }
    }
    if (std::ferror(f) != 0) ok = false;
    std::fclose(f);
    if (!ok) return false;
    out = body;
    return true;
}

bool writeWholeFile(const std::string& path, const std::string& body) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    const bool wrote = body.empty() || std::fwrite(body.data(), 1, body.size(), f) == body.size();
    const bool flushed = std::fflush(f) == 0;
    const bool closed = std::fclose(f) == 0;
    if (!(wrote && flushed && closed)) {
        std::remove(path.c_str());
        return false;
    }
    return true;
}

enum class RequestKind { None, V3, V2, Legacy, Unreadable, Unrecognised };

RequestKind classifyRequest(const std::string& body, Identity& identity, std::string& nonce) {
    if (body == kRequestContents) return RequestKind::Legacy;
    switch (classifyRequestBody(body, identity, nonce)) {
    case RequestVersion::V3: return RequestKind::V3;
    case RequestVersion::V2: return RequestKind::V2;
    case RequestVersion::None: break;
    }
    return RequestKind::Unrecognised;
}

// ---------------------------------------------------------------------------
// Journal v3. Bound to one installation and to the owned paths this transaction
// has already destroyed; a journal that proves neither is never resumed.
struct JournalState {
    bool exists = false;
    bool valid = false;
    int attempts = 0;
    Identity identity;
    // Nonce of the request this transaction was adopted from. A request that
    // still carries it is this transaction's leftover, not fresh authorisation.
    std::string adopted;
    // Bit i: boundary plan entry i was deleted and verified absent. This is the
    // reinstall boundary the distribution archive cannot reproduce, because
    // restoring the archive puts every one of those paths back.
    std::uint32_t gone = 0;
    std::string wk;
    std::string id;
    std::string lastPhase;
    std::string lastPath;
    // Where it was read from: the journal itself or the surviving .tmp.
    std::string source;
};

std::string journalId(const std::string& brk, const std::string& wk) {
    const std::string input = brk + "|" + wk;
    return switchu::sha256::dataHex(input.data(), input.size());
}

bool isHex(const std::string& text, std::size_t length) {
    if (text.size() != length) return false;
    for (char c : text) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

std::string goneMaskText(std::uint32_t gone) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    out.push_back(digits[(gone >> 4) & 0xf]);
    out.push_back(digits[gone & 0xf]);
    return out;
}

JournalState readJournal(const std::string& journalPath) {
    JournalState state{};
    std::string source = journalPath;
    std::FILE* f = std::fopen(source.c_str(), "rb");
    if (!f) {
        // A cut between removing the old journal and publishing the new one
        // leaves the complete temporary copy and nothing else. It is the same
        // transaction, so it is adopted instead of losing authorised work.
        source = journalPath + ".tmp";
        f = std::fopen(source.c_str(), "rb");
        if (!f) return state;
    }
    state.exists = true;
    state.source = source;

    std::string text;
    char buffer[512];
    std::size_t n;
    while ((n = std::fread(buffer, 1, sizeof(buffer), f)) > 0) text.append(buffer, n);
    std::fclose(f);

    // A v1 journal (magic + build_id) or a v2 journal (no boundary, no adopted
    // nonce) cannot prove what this one must prove, and a torn line is not a
    // journal at all. None of them is authority: the caller adjudicates them.
    const std::string magic = kJournalMagicV3;
    if (text.size() <= magic.size() || text.compare(0, magic.size(), magic) != 0) return state;

    std::string brk;
    std::string boundary;
    std::string goneText;
    bool sawKind = false;
    std::size_t pos = magic.size();
    while (pos < text.size()) {
        const std::size_t end = text.find('\n', pos);
        if (end == std::string::npos) return state;      // a cut line: not a journal
        const std::string line = text.substr(pos, end - pos);
        pos = end + 1;
        if (line.rfind("kind=", 0) == 0) {
            if (line.substr(5) != "uninstall") return state;
            sawKind = true;
        } else if (line.rfind("attempts=", 0) == 0) {
            state.attempts = std::atoi(line.c_str() + 9);
            if (state.attempts < 0) return state;
        } else if (line.rfind("adopted=", 0) == 0) {
            state.adopted = line.substr(8);
        } else if (line.rfind("boundary=", 0) == 0) {
            boundary = line.substr(9);
        } else if (line.rfind("gone=", 0) == 0) {
            goneText = line.substr(5);
        } else if (line.rfind("brk=", 0) == 0) {
            brk = line.substr(4);
        } else if (line.rfind("mtime=", 0) == 0) {
            // Diagnostic duplicate of the mtime already carried by brk=.
        } else if (line.rfind("wk=", 0) == 0) {
            state.wk = line.substr(3);
        } else if (line.rfind("id=", 0) == 0) {
            state.id = line.substr(3);
        } else if (line.rfind("last_phase=", 0) == 0) {
            state.lastPhase = line.substr(11);
        } else if (line.rfind("last_path=", 0) == 0) {
            state.lastPath = line.substr(10);
        }
    }

    Identity parsed{};
    if (!sawKind || brk.empty() || !parseIdentity(brk, parsed)) return state;
    if (!isHex(state.wk, 32) || !isHex(state.id, 64)) return state;
    if (journalId(brk, state.wk) != state.id) return state;
    // A transaction that cannot name its own request nonce, or the plan its bits
    // belong to, is not resumed: it must not guess
    // either way.
    if (!isHex(state.adopted, 32)) return state;
    if (boundary != kBoundaryPlanVersion) return state;
    if (!isHex(goneText, 2)) return state;
    state.gone = static_cast<std::uint32_t>(std::strtoul(goneText.c_str(), nullptr, 16));
    if (state.gone >= (1u << kBoundaryPlanCount)) return state;
    state.identity = parsed;
    state.valid = true;
    return state;
}

// Defined below with the other card helpers; the journal needs it first.
bool replaceFile(const std::string& tmp, const std::string& dst);

bool writeJournal(const std::string& journalPath, const JournalState& state) {
#if !defined(__SWITCH__) || defined(SWITCHU_TEST)
    if (g_journalWriteFaultHook && g_journalWriteFaultHook()) return false;
#endif
    const std::string brk = state.identity.text();
    std::string body = kJournalMagicV3;
    body += "kind=uninstall\n";
    body += "attempts=" + std::to_string(state.attempts) + "\n";
    body += "adopted=" + state.adopted + "\n";
    body += "boundary=" + std::string(kBoundaryPlanVersion) + "\n";
    body += "gone=" + goneMaskText(state.gone) + "\n";
    body += "brk=" + brk + "\n";
    body += "mtime=" + std::to_string(state.identity.mtime) + "\n";
    body += "wk=" + state.wk + "\n";
    body += "id=" + journalId(brk, state.wk) + "\n";
    if (!state.lastPhase.empty()) body += "last_phase=" + state.lastPhase + "\n";
    if (!state.lastPath.empty()) body += "last_path=" + state.lastPath + "\n";

    const std::string tmpPath = journalPath + ".tmp";
    if (!writeWholeFile(tmpPath, body)) {
        std::remove(tmpPath.c_str());
        return false;
    }
    if (!replaceFile(tmpPath, journalPath)) {
        // The temporary copy is left in place on purpose: if the destination was
        // already removed, it is the only surviving record of the transaction.
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Neutralisation. Ambiguous or foreign state is moved aside, never deleted, so
// a diagnostic survives and no version reads it as an active marker again.
// Every critical removal goes through here: a failure is a result, not noise.
bool commitCard(const char* reason) {
#if !defined(__SWITCH__) || defined(SWITCHU_TEST)
    if (g_commitFaultHook && g_commitFaultHook(reason)) return false;
#endif
    return switchu::commitSdCard(reason);
}

// Publish `tmp` as `dst`. fsFsRenameFile does not replace an existing file, so
// the destination is removed first; the commit before the rename makes that
// removal durable while the complete temporary file still exists.
bool replaceFile(const std::string& tmp, const std::string& dst) {
    if (!commitCard("publish temporary file")) return false;
    if (std::remove(dst.c_str()) != 0 && errno != ENOENT) return false;
    if (std::rename(tmp.c_str(), dst.c_str()) != 0) return false;
    return commitCard("publish rename");
}

bool removePath(const std::string& path) {
#if !defined(__SWITCH__) || defined(SWITCHU_TEST)
    if (g_removeFaultHook && g_removeFaultHook(path)) return false;
#endif
    return std::remove(path.c_str()) == 0 || errno == ENOENT;
}

bool renameAside(const std::string& from, const std::string& to) {
#if !defined(__SWITCH__) || defined(SWITCHU_TEST)
    if (g_renameFaultHook && g_renameFaultHook(from, to)) return false;
#endif
    // The caller turns a failure into Blocked, so the ambiguous state stays on
    // the card with authority untouched. Deleting the source here would destroy
    // the only diagnostic and contradict "moved aside, never deleted".
    std::remove(to.c_str());
    return std::rename(from.c_str(), to.c_str()) == 0;
}

struct AuthorityResult {
    bool gone = false;
    bool journalRemoved = false;
    std::string failedPath;
    std::string phase;
    int error = 0;
};

AuthorityResult disableOrRemoveAuthority(const std::string& overrideDir) {
    AuthorityResult result{};
    const std::string exefs = overrideDir + "/exefs.nsp";
    const std::string disabled = overrideDir + "/exefs.nsp.disabled";
    const std::string journal = overrideDir + "/uninstall.journal";
    struct stat info {};

    // 1. The override binary goes first: without it the daemon cannot run, so a
    //    failure here leaves a recoverable state instead of a half purge.
    if (!removePath(exefs)) {
        result.error = errno == 0 ? EACCES : errno;
    }
    if (stat(exefs.c_str(), &info) == 0) {
        if (std::rename(exefs.c_str(), disabled.c_str()) != 0) {
            result.error = errno;
        }
    }
    // The commit is what makes the removal durable. A namespace that no longer
    // shows the file but whose flush failed can come back after a power cut, so
    // it is not treated as gone.
    const bool committed = commitCard("disable uninstall authority");
    if (!committed) {
        result.gone = false;
        result.failedPath = exefs;
        result.phase = "commit-authority";
        result.error = EIO;
        return result;
    }
    const bool gone = (stat(exefs.c_str(), &info) != 0 && errno == ENOENT);
    if (!gone) {
        result.gone = false;
        result.failedPath = exefs;
        result.phase = "authority-remove";
        if (result.error == 0) result.error = errno;
        return result;
    }

    // 2. Journal and directory only after the authority is confirmed gone.
    removePath(journal);
    removePath(disabled);
    std::string failed;
    const bool treeGone = switchu::removeRecursive(overrideDir, &failed);
    if (!treeGone) {
        result.gone = true;
        result.journalRemoved = stat(journal.c_str(), &info) != 0;
        result.failedPath = failed;
        result.phase = "authority-tree";
        result.error = errno;
        return result;
    }
    commitCard("authority purged");
    result.gone = true;
    result.journalRemoved = true;
    return result;
}

std::string randomHex32() {
    std::uint8_t bytes[16]{};
#if defined(__SWITCH__)
    randomGet(bytes, sizeof(bytes));
#else
    std::uint64_t seed = static_cast<std::uint64_t>(std::rand()) ^
                         static_cast<std::uint64_t>(std::time(nullptr)) << 13;
    for (std::size_t i = 0; i < sizeof(bytes); ++i) {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        bytes[i] = static_cast<std::uint8_t>(seed >> 33);
    }
#endif
    return switchu::sha256::dataHex(bytes, sizeof(bytes)).substr(0, 32);
}

} // namespace
} // namespace switchu::daemon::self_uninstall
namespace switchu::daemon::self_uninstall {
namespace {

using namespace switchu::self_uninstall;

bool sameFile(const std::string& a, const std::string& b) {
    std::FILE* fa = std::fopen(a.c_str(), "rb");
    if (!fa) return false;
    std::FILE* fb = std::fopen(b.c_str(), "rb");
    if (!fb) { std::fclose(fa); return false; }
    bool same = true;
    char ba[4096], bb[4096];
    while (same) {
        const std::size_t na = std::fread(ba, 1, sizeof(ba), fa);
        const std::size_t nb = std::fread(bb, 1, sizeof(bb), fb);
        same = (na == nb) && (std::memcmp(ba, bb, na) == 0);
        if (na == 0 || na < sizeof(ba)) break;
    }
    std::fclose(fa);
    std::fclose(fb);
    return same;
}

// Restores the player's Homebrew Menu across every loader variant.
//
// Ownership is decided by the loader's own NRO/NACP name, not by comparing its
// bytes with a copy that a newer build may have replaced. A byte comparison stays
// as a fallback for a loader whose header the card could not read back. The
// original backup is never deleted when the file in place is the player's.
bool restorePlayerHbmenu(const std::string& root) {
    const std::string hbmenu = joinRoot(root, kRelHbmenu);
    const std::string backup = joinRoot(root, kRelHbmenuBackup);
    const std::string backupPrev = backup + ".prev";
    const std::string parked = joinRoot(root, kRelHbmenuParked);
    const std::string tmp = hbmenu + ".omnilaunch-tmp";
    const std::string loader = joinRoot(root, kRelLoaderNro);
    const std::string standaloneLoader = joinRoot(root, kRelStandaloneLoaderNro);
    struct stat info {};

    // An install cut short leaves .prev and .tmp behind. Neither is the player's
    // file, and both would otherwise outlive a full removal.
    if (stat(backup.c_str(), &info) != 0 && stat(backupPrev.c_str(), &info) == 0) {
        if (!renameAside(backupPrev, backup)) {
            switchu::FileLog::log("[uninstall] could not recover hbmenu backup from .prev");
            return false;
        }
    }
    if (stat(tmp.c_str(), &info) == 0 && std::remove(tmp.c_str()) != 0) {
        switchu::FileLog::log("[uninstall] could not remove staged hbmenu temp: %s", strerror(errno));
        return false;
    }
    std::remove(backupPrev.c_str());

    if (stat(backup.c_str(), &info) != 0) {
        if (stat(parked.c_str(), &info) == 0) std::remove(parked.c_str());
        return true;
    }

    const bool hbmenuExists = (stat(hbmenu.c_str(), &info) == 0);
    if (hbmenuExists && sameFile(hbmenu, backup)) {
        switchu::FileLog::log("[uninstall] hbmenu.nro already matches original backup; cleaning backup file");
        std::remove(backup.c_str());
        std::remove(parked.c_str());
        return true;
    }
    if (!hbmenuExists) {
        std::remove(parked.c_str());
        const bool ok = std::rename(backup.c_str(), hbmenu.c_str()) == 0;
        switchu::FileLog::log("[uninstall] hbmenu.nro restored from backup: %s", ok ? "ok" : "FAIL");
        if (!ok) switchu::FileLog::log("[uninstall] hbmenu restore error: %s", strerror(errno));
        return ok;
    }

    const bool isOurLoader = switchu::nro::isProductLoader(hbmenu) ||
                             sameFile(hbmenu, loader) || sameFile(hbmenu, standaloneLoader);
    if (isOurLoader) {
        std::remove(parked.c_str());
        if (std::rename(hbmenu.c_str(), parked.c_str()) != 0) {
            switchu::FileLog::log("[uninstall] failed to park loader hbmenu: %s", strerror(errno));
            return false;
        }
        if (std::rename(backup.c_str(), hbmenu.c_str()) == 0) {
            std::remove(parked.c_str());
            switchu::FileLog::log("[uninstall] hbmenu.nro restored over loader: ok");
            return true;
        }
        std::rename(parked.c_str(), hbmenu.c_str());
        switchu::FileLog::log("[uninstall] hbmenu.nro restore failed; reverted loader: %s", strerror(errno));
        return false;
    }

    // The player replaced hbmenu after the loader was installed: keep both.
    switchu::FileLog::log("[uninstall] custom or divergent hbmenu.nro preserved; backup retained");
    std::remove(parked.c_str());
    return true;
}

bool writeResidualReport(const std::string& path, const JournalState& journal, const std::string& failedPath,
                         bool superseded = false) {
#if !defined(__SWITCH__) || defined(SWITCHU_TEST)
    if (g_residualWriteFaultHook && g_residualWriteFaultHook(path)) return false;
#endif
    // Rewritten, not appended: a boot that keeps retrying must not grow the file.
    std::ofstream out(path, std::ios::trunc);
    if (!out.is_open()) return false;
    if (superseded) {
        // The player reinstalled; telling them to remove OmniLaunch "again" would
        // describe the opposite of what just happened. Nothing was destroyed and
        // nothing will be, so the recovery line is about the cancelled request.
        out << "The earlier removal was cancelled because this installation replaced it; "
               "nothing else will be deleted automatically.\n";
    } else {
        out << "OmniLaunch self-uninstall did not complete; nothing else will be deleted automatically.\n";
    }
    out << "Attempts: " << journal.attempts << "\n";
    if (!journal.lastPhase.empty()) out << "Phase: " << journal.lastPhase << "\n";
    if (!failedPath.empty()) out << "First failed path: " << failedPath << "\n";
    if (!superseded)
        out << "Recovery: remove OmniLaunch from the SD card manually, or ask it to remove itself again.\n";
    out.flush();
    const bool ok = out.good();
    out.close();
    return ok && commitCard("write uninstall residual report");
}

} // namespace

StagedRequestResult applyStagedRequest(const std::string& root, ExecutionStats* stats) {
    const std::string requestFile = joinRoot(root, kRelRequest);
    const std::string overrideDir = joinRoot(root, kRelOverrideDirectory);
    const std::string journalFile = joinRoot(root, kRelJournal);
    const std::string staleJournalFile = joinRoot(root, kRelJournalStale);
    const std::string unresolvedRequestFile = joinRoot(root, kRelRequestUnresolved);
    const std::string residualFile = joinRoot(root, kRelResidualReport);
    const std::string identityFile = joinRoot(root, kRelIdentity);

    ExecutionStats scratch{};
    if (!stats) stats = &scratch;

    // Renames `from` to `to` when it exists. Shared by neutralisation and by the
    // failures where a request must not survive as authority.
    //
    // Only ENOENT means there is nothing to move. Any other stat error leaves the
    // source unverified: reporting it as moved would let a request or a journal
    // stay on the card as authority while the caller records it as inert.
    const auto moveAside = [&](const std::string& from, const std::string& to) {
        struct stat fromStat {};
        if (stat(from.c_str(), &fromStat) != 0) return errno == ENOENT;
        return renameAside(from, to);
    };

    bool requestExists = false;
    const bool requestRegular = inspectRegularFile(requestFile.c_str(), requestExists);
    // Only ENOENT means the journal is absent. A non-ENOENT
    // stat error (EIO, ENOTDIR, ...) or a path that exists but is not a regular
    // file leaves it unverified; that is never a fresh start. It is the same
    // conservative rule as inspectRegularFile and the legacy precondition.
    bool journalExists = false;
    bool journalUnreadable = false;
    std::string journalErrorPath;
    {
        bool exists = false;
        if (inspectRegularFile(journalFile.c_str(), exists)) {
            journalExists = true;
        } else if (exists) {
            journalExists = true;
            journalUnreadable = true;
            journalErrorPath = journalFile;
        } else {
            exists = false;
            const std::string journalTemporary = journalFile + ".tmp";
            if (inspectRegularFile(journalTemporary.c_str(), exists)) {
                journalExists = true;
            } else if (exists) {
                journalExists = true;
                journalUnreadable = true;
                journalErrorPath = journalTemporary;
            }
        }
    }
    if (journalUnreadable) {
        switchu::FileLog::log("[uninstall] CRITICAL: uninstall journal is unreadable: %s",
                              strerror(errno));
        stats->phase = "journal-stat";
        stats->firstFailedPath = journalErrorPath;
        return StagedRequestResult::Blocked;
    }
    if (!requestExists && !journalExists) return StagedRequestResult::None;

    // The running installation, judged by its daemon override binary. Unreadable
    // means unknown, and unknown is never authority for destruction.
    Identity installed{};
    const bool installedKnown = readIdentity(identityFile, installed);

    Identity requested{};
    std::string requestNonce;
    RequestKind kind = RequestKind::None;
    if (requestExists) {
        std::string body;
        if (!requestRegular) {
            kind = RequestKind::Unrecognised;
        } else if (!readWholeFile(requestFile, body)) {
            kind = RequestKind::Unreadable;
        } else {
            kind = classifyRequest(body, requested, requestNonce);
        }
    }
    // Only a v3 request can authorise destruction: it names this installation AND
    // carries a nonce, which is what separates a fresh confirmation from the
    // request a journal already adopted (its consume failed, so it survived).
    const bool requestIsAuthority = kind == RequestKind::V3 && installedKnown && requested == installed;

    JournalState journal{};
    if (journalExists) {
        journal = readJournal(journalFile);
        if (journal.valid && !journal.source.empty() && journal.source != journalFile) {
            // Only the temporary copy survived: make it the journal before
            // anything rewrites it, or the sole record would be overwritten.
            if (!replaceFile(journal.source, journalFile)) {
                switchu::FileLog::log("[uninstall] could not promote the surviving journal copy");
                // The request this boot saw is not authority when the transaction
                // cannot be persisted. Moving it aside (best effort) keeps it from
                // re-keying a purge after the player re-extracts the archive; if
                // the card refuses even that, the request stays and is the exact
                // remaining limitation.
                if (moveAside(requestFile, unresolvedRequestFile)) {
                    // Ask the card to commit the neutralising rename. Best
                    // effort, as at the other sites: the rename already happened in
                    // this boot; a refused commit leaves its durability to the next
                    // attempt and proves no power-loss durability.
                    commitCard("publish unresolved request");
                } else
                    switchu::FileLog::log(
                        "[uninstall] CRITICAL: could not move the request aside: %s", strerror(errno));
                stats->phase = "journal-promote";
                return StagedRequestResult::Blocked;
            }
            journal.source = journalFile;
        }
    }

    const auto neutralise = [&](const char* reason, StagedRequestResult success) {
        // Every path is handled only when it exists: a truncated temporary copy
        // with no journal must not turn every boot into a permanent Blocked.
        std::vector<std::string> failed;
        if (journalExists) {
            if (!moveAside(journalFile, staleJournalFile)) failed.push_back(journalFile);
            if (!moveAside(journalFile + ".tmp", staleJournalFile + ".tmp"))
                failed.push_back(journalFile + ".tmp");
        }
        if (requestExists) {
            if (moveAside(requestFile, unresolvedRequestFile)) {
                // Ask the card to commit the rename that makes this request
                // inert in this boot (best effort; a refusal proves no durability).
                commitCard("publish unresolved request");
            } else {
                failed.push_back(requestFile);
            }
        }
        switchu::FileLog::log("[uninstall] %s; no destructive work performed", reason);
        if (!failed.empty()) {
            switchu::FileLog::log("[uninstall] CRITICAL: could not neutralise %s: %s",
                                   failed.front().c_str(), strerror(errno));
            stats->firstFailedPath = failed.front();
            stats->phase = "neutralise";
            return StagedRequestResult::Blocked;
        }
        return success;
    };

    // CRASH-CONSISTENT ORDER: journal first (committed), request second. Both the
    // original request and a renewed confirmation go through here, so a re-key is
    // the same transaction start as the first one.
    const auto startTransaction = [&]() {
        journal = JournalState{};
        journal.valid = true;
        journal.attempts = 0;
        journal.identity = installed;
        journal.adopted = requestNonce;
        journal.gone = 0;
        journal.wk = randomHex32();
        std::error_code ec;
        std::filesystem::create_directories(overrideDir, ec);
        if (!writeJournal(journalFile, journal)) {
            switchu::FileLog::log("[uninstall] CRITICAL: could not write the journal: %s; not purging",
                                   strerror(errno));
            stats->journalPersistenceFailed = true;
            stats->phase = "journal-write";
            stats->firstFailedPath = journalFile;
            return false;
        }
        journalExists = true;
        return true;
    };

    const auto consumeRequest = [&]() {
        if (!requestExists) return true;
        if (!removePath(requestFile)) {
            switchu::FileLog::log("[uninstall] could not consume the request: %s; journal kept", strerror(errno));
            stats->phase = "request-consume";
            stats->firstFailedPath = requestFile;
            return false;
        }
        requestExists = false;
        commitCard("consume uninstall request");
        switchu::FileLog::log("[uninstall] staged request consumed into transaction journal");
        return true;
    };

    // The previous transaction is not authority over the installation on the card.
    // Neutralise it (renames only), leave a diagnostic, and let this boot continue
    // as what it is: a different installation the player did not ask to remove.
    // No reboot, and no permanent Blocked, which would also refuse the staged
    // update the player downloaded afterwards.
    const auto supersede = [&](const char* phase, const std::string& evidencePath) {
        JournalState report = journal;
        report.lastPhase = phase;
        report.lastPath = evidencePath;
        stats->residualReportWritten = writeResidualReport(residualFile, report, evidencePath, true);
        if (!stats->residualReportWritten)
            switchu::FileLog::log("[uninstall] CRITICAL: could not write the residual report");
        stats->phase = phase;
        return neutralise("earlier removal superseded; it is not authority over this installation",
                          StagedRequestResult::Superseded);
    };

    // --- Adjudication. Only a v3 request for THIS installation, or a v3 journal
    // that still proves its binding and its boundary, may destroy anything.
    if (journalExists && !journal.valid) {
        if (!requestIsAuthority) return neutralise("unrecognised, torn, v1 or v2 journal", StagedRequestResult::Stale);
        switchu::FileLog::log("[uninstall] journal unusable but a v3 request is valid for this installation; re-keying");
        if (!startTransaction()) return StagedRequestResult::Blocked;
        if (!consumeRequest()) return StagedRequestResult::Blocked;
    } else if (journalExists) {
        const bool sameInstallation = installedKnown && journal.identity == installed;
        if (!sameInstallation) return neutralise("journal belongs to another or unverifiable installation",
                                                 StagedRequestResult::Stale);

        // A request that still carries the nonce this transaction adopted is its
        // own leftover, never a new confirmation: an identical reinstall would
        // otherwise reproduce it and re-authorise the removal.
        const bool freshRequest = requestIsAuthority && requestNonce != journal.adopted;

        // 1. The boundary the distribution cannot reproduce. Bytes and mtime are
        //    reproducible by re-extracting the same zip (it carries a fixed
        //    timestamp); a path this transaction deleted and recorded coming back
        //    is not, because restoring the archive restores it by definition.
        int reappeared = -1;
        for (std::size_t i = 0; i < kBoundaryPlanCount && reappeared < 0; ++i) {
            if ((journal.gone & (1u << i)) == 0) continue;
            struct stat goneInfo {};
            if (stat(joinRoot(root, kBoundaryPlan[i]).c_str(), &goneInfo) == 0)
                reappeared = static_cast<int>(i);
        }
        // 2. Same bytes but a different timestamp: the file was written again, or
        //    the timestamp the console reports is not stable. Either way this
        //    transaction cannot prove it still owns the installation it started
        //    on, and a purge would be a guess. `st_mtime` never decides a purge,
        //    only whether the transaction still holds; the boundary above is what
        //    proves a reinstall. A timestamp that could not be read (0) is not
        //    evidence: libnx derives it from the time service, which is not up at
        //    every point of the boot, so only two real values that disagree count.
        //    It only speaks while nothing has been deleted yet: once a deletion is
        //    recorded and no recorded path came back, the boundary itself proves
        //    the installation was not restored, and a timestamp that drifts must
        //    not stop a removal whose menu may already be gone.
        const bool mtimeKnown = journal.identity.mtime != 0 && installed.mtime != 0;
        const bool rewritten = journal.gone == 0 && mtimeKnown &&
                               installed.mtime != journal.identity.mtime;

        if (reappeared >= 0 || rewritten) {
            const std::string evidence = reappeared >= 0
                ? joinRoot(root, kBoundaryPlan[reappeared])
                : identityFile;
            switchu::FileLog::log(
                "[uninstall] installation %s since this transaction started "
                "(recorded-path-exists=%d journal=%lld installed=%lld); not purging",
                reappeared >= 0 ? "was reinstalled" : "was written again",
                reappeared >= 0 ? 1 : 0,
                static_cast<long long>(journal.identity.mtime),
                static_cast<long long>(installed.mtime));
            if (freshRequest) {
                switchu::FileLog::log("[uninstall] a new confirmation re-authorises the transaction");
                if (!startTransaction()) return StagedRequestResult::Blocked;
                if (!consumeRequest()) return StagedRequestResult::Blocked;
            } else {
                return supersede(reappeared >= 0 ? "installation-reinstalled" : "installation-rewritten",
                                 evidence);
            }
        } else if (requestIsAuthority && requestNonce == journal.adopted) {
            // This transaction's own leftover request. It is not authority by
            // itself, and consuming it now keeps it from looking like a fresh
            // confirmation if the journal is ever neutralised.
            if (!removePath(requestFile))
                switchu::FileLog::log("[uninstall] leftover request still cannot be consumed; the journal records it");
            else
                requestExists = false;
        } else if (requestIsAuthority) {
            // A new confirmation for the same installation, staged while the card
            // still holds it. Adopt it here, before the attempt budget is read: a
            // confirmation that is left dangling on the card is exactly what would
            // re-authorise a purge once a reinstall restores the recorded paths.
            // Its own budget starts now; the deletions already recorded stay
            // recorded, because they are still gone.
            switchu::FileLog::log("[uninstall] new confirmation for this transaction; adopting it");
            journal.adopted = requestNonce;
            journal.attempts = 0;
            if (!writeJournal(journalFile, journal)) {
                switchu::FileLog::log("[uninstall] CRITICAL: could not adopt the request: %s; not purging",
                                       strerror(errno));
                // This confirmation was seen and not adopted. Leaving it on the
                // card would let it re-key the transaction after a re-extraction
                // and purge the fresh copy; moving it aside makes it inert now.
                // Best effort: a card that refuses the rename keeps the request,
                // and that exact case is the remaining limitation.
                if (moveAside(requestFile, unresolvedRequestFile)) {
                    // Ask the card to commit the neutralisation of the
                    // unadopted confirmation (best effort; a refusal proves no
                    // durability).
                    commitCard("publish unresolved request");
                } else
                    switchu::FileLog::log(
                        "[uninstall] CRITICAL: could not move the request aside: %s", strerror(errno));
                stats->journalPersistenceFailed = true;
                stats->phase = "journal-adopt";
                stats->firstFailedPath = journalFile;
                return StagedRequestResult::Blocked;
            }
            if (!consumeRequest()) return StagedRequestResult::Blocked;
        }
    }

    if (!journalExists) {
        if (!requestIsAuthority) {
            const char* reason = "unrecognised request preserved";
            if (kind == RequestKind::Legacy) reason = "legacy v1 request is ambiguous; preserved";
            else if (kind == RequestKind::V2) reason = "v2 request cannot prove a fresh confirmation; preserved";
            else if (kind == RequestKind::V3 && !installedKnown) reason = "request identity unverifiable; preserved";
            else if (kind == RequestKind::V3) reason = "request is for a different installation; preserved";
            else if (kind == RequestKind::Unreadable) reason = "request unreadable; preserved";
            return neutralise(reason, StagedRequestResult::Stale);
        }
        if (!startTransaction()) return StagedRequestResult::Blocked;
        if (!consumeRequest()) return StagedRequestResult::Blocked;
    }

    // --- Bounded attempts. Exhaustion is a terminal diagnosis, not a purge.
    if (journal.attempts >= kMaxAttempts) {
        switchu::FileLog::log("[uninstall] maximum cleanup attempts reached (%d); stopping destructive work",
                               journal.attempts);
        stats->residualReportWritten = writeResidualReport(residualFile, journal, journal.lastPath);
        if (!stats->residualReportWritten)
            switchu::FileLog::log("[uninstall] CRITICAL: could not write the residual report");
        stats->phase = "attempts-exhausted";
        stats->failedItems++;
        return StagedRequestResult::Abandoned;
    }

    journal.attempts++;
    if (!writeJournal(journalFile, journal)) {
        switchu::FileLog::log("[uninstall] CRITICAL: could not record attempt %d: %s; not purging",
                               journal.attempts, strerror(errno));
        stats->journalPersistenceFailed = true;
        stats->phase = "journal-attempt";
        return StagedRequestResult::Blocked;
    }
    switchu::FileLog::log("[uninstall] applying full purge (attempt %d)", journal.attempts);

    // 1. Homebrew Menu.
    const bool hbOk = restorePlayerHbmenu(root);
    stats->hbmenuRestored = hbOk;

    // 2. Ownership-aware inventory removal of every non-daemon component.
    bool allRemoved = hbOk;
    std::string failedPath;
    std::string failedPhase;
    // The phase of the first failure is kept; later failures fill only what
    // is still empty. failedPath still takes the first failed path.
    if (!hbOk) { failedPhase = "hbmenu"; }

    std::atomic<uint64_t> count{0};

    // The start-up legacy migration renames switch/SwitchU into switch/OmniLaunch.
    // It runs before this function, and the source is only removed in phase 3, so a
    // leftover it could not move would be renamed into the boundary path on the
    // next boot and read as a reinstall. The source goes first, while nothing is
    // recorded yet; a failure here is retried in phase 3 with the other legacy
    // paths, and it keeps the boundary entry it migrates into from being deleted
    // and recorded until it is gone (legacySourceForBoundary).
    {
        const std::string legacyPath = joinRoot(root, kRelLegacyMenuDirectory);
        std::string legacyFailed;
        if (!switchu::removeRecursive(legacyPath, &legacyFailed, &count)) {
            switchu::FileLog::log("[uninstall] legacy menu directory not removed yet: %s", legacyFailed.c_str());
            if (stats->firstFailedPath.empty()) stats->firstFailedPath = legacyFailed;
        }
    }

    // 2. Boundary phase: the archive-owned paths, each deletion recorded in the
    //    journal before the next one starts. This is what makes a reinstall of the
    //    same archive visible even when the zip reproduces bytes and timestamps by
    //    design: restoring the archive restores exactly the paths the record says
    //    this transaction deleted. A failed deletion keeps its bit clear and the
    //    attempt continues; the next attempt retries that path.
    for (std::size_t i = 0; i < kBoundaryPlanCount; ++i) {
        const std::string path = joinRoot(root, kBoundaryPlan[i]);
        // Already deleted and recorded by an earlier attempt: nothing to remove
        // and nothing to rewrite, which keeps a retry to one journal write.
        if ((journal.gone & (1u << i)) != 0) {
            struct stat recorded {};
            if (stat(path.c_str(), &recorded) != 0) continue;
        }
        // A legacy source the boot migration would rename into this entry is a
        // precondition: deleting and recording the entry while the source still
        // exists would let the next boot recreate a recorded path and read as a
        // reinstall with the menu already gone. Skip the entry; the attempt ends
        // non-terminal and the next one retries it.
        const char* legacySource = legacySourceForBoundary(i);
        if (legacySource) {
            const std::string legacyPath = joinRoot(root, legacySource);
            struct stat legacyInfo {};
            // Only ENOENT proves the source is gone. A present source, and
            // any other stat error (EIO, ENOTDIR, ...), keep the entry: deleting
            // and recording it while the source may still exist lets the next
            // boot's migration recreate a recorded path and read as a reinstall
            // with the menu already gone.
            const int legacyStat = stat(legacyPath.c_str(), &legacyInfo);
            if (legacyStat == 0 || errno != ENOENT) {
                allRemoved = false;
                switchu::FileLog::log("[uninstall] keeping %s: its legacy source %s is %s",
                                       path.c_str(), legacyPath.c_str(),
                                       legacyStat == 0 ? "still there" : "unreadable");
                if (stats->firstFailedPath.empty()) stats->firstFailedPath = legacyPath;
                if (failedPath.empty()) failedPath = legacyPath;
                if (failedPhase.empty()) failedPhase = "legacy-precondition";
                continue;
            }
        }
        std::string itemFailed;
        if (!switchu::removeRecursive(path, &itemFailed, &count)) {
            allRemoved = false;
            switchu::FileLog::log("[uninstall] failed to remove path: %s", itemFailed.c_str());
            if (stats->firstFailedPath.empty()) stats->firstFailedPath = itemFailed;
            if (failedPath.empty()) failedPath = itemFailed;
            if (failedPhase.empty()) failedPhase = "inventory";
            continue;
        }
        struct stat goneInfo {};
        if (stat(path.c_str(), &goneInfo) == 0) {
            allRemoved = false;
            switchu::FileLog::log("[uninstall] path still present after removal: %s", path.c_str());
            if (stats->firstFailedPath.empty()) stats->firstFailedPath = path;
            if (failedPath.empty()) failedPath = path;
            if (failedPhase.empty()) failedPhase = "inventory";
            continue;
        }
        journal.gone |= (1u << i);
        if (!writeJournal(journalFile, journal)) {
            // The deletion happened and its record did not. Re-running an absent
            // path is idempotent, so the next boot simply retries; a reinstall
            // that lands exactly in this window is a known limitation of the
            // design. Every later path is
            // protected by the bits already recorded.
            switchu::FileLog::log(
                "[uninstall] CRITICAL: could not record boundary progress at %s: %s; not purging further",
                path.c_str(), strerror(errno));
            stats->journalPersistenceFailed = true;
            stats->phase = "journal-progress";
            stats->firstFailedPath = path;
            return StagedRequestResult::Blocked;
        }
    }

    // 3. The rest of the product's paths: removed in the same attempt, but not
    //    part of the boundary (see kBoundaryPlan for why each one is excluded).
    const std::string remainingPaths[] = {
        joinRoot(root, kRelMenuNro),
        joinRoot(root, kRelLoaderStandaloneNro),
        joinRoot(root, kRelManagerNro),
        joinRoot(root, kRelUltrahandPackageDirectory),
        joinRoot(root, kRelManagerBootLog),
        joinRoot(root, kRelLegacyMenuDirectory),
        joinRoot(root, kRelLegacyMenuNro),
        joinRoot(root, kRelLegacyLoaderDirectory),
        joinRoot(root, kRelLegacyLoaderNro),
        joinRoot(root, kRelLegacyManagerDirectory),
        joinRoot(root, kRelLegacyManagerNro),
        joinRoot(root, kRelLegacyUltrahandPackageDirectory),
        joinRoot(root, kRelLegacyBackupDirectory),
        joinRoot(root, kRelLegacyConfigDirectory),
        joinRoot(root, kRelBackupDirectory),
    };
    const std::string configDir = joinRoot(root, kRelConfigDirectory);

    // Phases 3 and 4 do not run until at least one boundary deletion is recorded.
    // An attempt that deleted nothing archive-owned has not proven which
    // installation it is working on, and every further path it removed would widen
    // the window in which a re-extraction cannot be told from the interrupted
    // removal. What still runs with gone == 0 is the hbmenu restore (phase 1) and
    // the legacy-source removal above: the first puts the player's own launcher
    // back, the second clears the folder the migration would otherwise rename into
    // a boundary path. The attempt then ends Pending (or Abandoned) with its
    // authority intact, and the next one retries the boundary.
    if (journal.gone == 0) {
        switchu::FileLog::log("[uninstall] no archive-owned path deleted; keeping the rest for the next attempt");
        allRemoved = false;
        if (failedPath.empty()) failedPath = joinRoot(root, kBoundaryPlan[0]);
        if (failedPhase.empty()) failedPhase = "inventory";
    } else {
        for (const auto& p : remainingPaths) {
            std::string itemFailed;
            if (!switchu::removeRecursive(p, &itemFailed, &count)) {
                allRemoved = false;
                switchu::FileLog::log("[uninstall] failed to remove path: %s", itemFailed.c_str());
                if (stats->firstFailedPath.empty()) stats->firstFailedPath = itemFailed;
                if (failedPath.empty()) failedPath = itemFailed;
                if (failedPhase.empty()) failedPhase = "inventory";
            }
        }

        // 4. Configuration, themes, artwork, cache and the log directory.
        switchu::FileLog::close();
        std::string configFailed;
        if (!switchu::removeRecursive(configDir, &configFailed, &count)) {
            allRemoved = false;
            if (stats->firstFailedPath.empty()) stats->firstFailedPath = configFailed;
            if (failedPath.empty()) failedPath = configFailed;
            if (failedPhase.empty()) failedPhase = "config";
            #if defined(__SWITCH__)
            svcOutputDebugString("[OmniLaunch-daemon] config purge incomplete", 43);
            #endif
        }
    }
    stats->removedItems = static_cast<uint32_t>(count.load());

    // 5. Verification, not the absence of an error return.
    bool residualsExist = false;
    struct stat verifySt {};
    if (stat(configDir.c_str(), &verifySt) == 0) residualsExist = true;
    for (std::size_t i = 0; i < kBoundaryPlanCount && !residualsExist; ++i) {
        if (stat(joinRoot(root, kBoundaryPlan[i]).c_str(), &verifySt) == 0) residualsExist = true;
    }
    for (const auto& p : remainingPaths) {
        if (residualsExist) break;
        if (stat(p.c_str(), &verifySt) == 0) residualsExist = true;
    }

    if (allRemoved && !residualsExist) {
        const AuthorityResult authority = disableOrRemoveAuthority(overrideDir);
        stats->authorityRemoved = authority.gone;
        commitCard("self-uninstall complete");
        if (!authority.gone) {
            switchu::FileLog::log("[uninstall] purge complete but cleanup authority remains (%s): %s",
                                   authority.phase.c_str(), strerror(authority.error));
            stats->phase = authority.phase.empty() ? "authority" : authority.phase;
            if (stats->firstFailedPath.empty()) stats->firstFailedPath = authority.failedPath;
            stats->failedItems++;
            return StagedRequestResult::Blocked;
        }
        #if defined(__SWITCH__)
        svcOutputDebugString("[OmniLaunch-daemon] full purge applied; stock qlaunch starts now", 61);
        #endif
        return StagedRequestResult::Applied;
    }

    // Residuals: retry while there is budget, then stop for good.
    journal.lastPhase = failedPhase.empty() ? "verify" : failedPhase;
    journal.lastPath = failedPath;
    writeJournal(journalFile, journal);
    if (journal.attempts < kMaxAttempts) {
        commitCard("self-uninstall partial progress");
        return StagedRequestResult::Pending;
    }

    stats->residualReportWritten = writeResidualReport(residualFile, journal, failedPath);
    if (!stats->residualReportWritten)
        switchu::FileLog::log("[uninstall] CRITICAL: could not write the residual report");
    commitCard("self-uninstall residual commit");
    stats->phase = "residuals";
    stats->failedItems++;
    return StagedRequestResult::Abandoned;
}

} // namespace switchu::daemon::self_uninstall
