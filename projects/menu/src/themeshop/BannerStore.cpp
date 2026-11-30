#include "themeshop/BannerStore.hpp"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>

namespace themeshop::banners {
namespace {
namespace fs = std::filesystem;

bool readFile(const std::string& path, std::string& out) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const auto size = f.tellg();
    if (size < 0 || size > static_cast<std::streamoff>(kMaxCatalogBytes)) return false;
    f.seekg(0);
    out.assign(std::istreambuf_iterator<char>(f), {});
    return !f.bad();
}

bool writeFile(const std::string& path, const std::string& data) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size() &&
              std::fflush(f) == 0;
    if (std::fclose(f) != 0) ok = false;
    if (!ok) std::remove(path.c_str());
    return ok;
}
} // namespace

bool saveCatalog(const std::string& dir, const std::string& rawJson, std::int64_t fetchedAtUnix) {
    // Never persist something that would not be accepted on load.
    Catalog check;
    if (!parse(rawJson, check)) return false;
    std::error_code ec;
    fs::create_directories(dir, ec);
    const std::string path = dir + "/catalog.json";
    const std::string tmp = path + ".tmp";
    const std::string bak = path + ".bak";
    if (ec || !writeFile(tmp, rawJson)) return false;
    // Read the temporary file back: a short or corrupted write must not
    // replace the last good copy.
    std::string verify;
    Catalog verified;
    if (!readFile(tmp, verify) || verify != rawJson || !parse(verify, verified)) {
        std::remove(tmp.c_str());
        return false;
    }
    // Keep the previous good file until the new one is in place (FAT has no
    // atomic replace): final -> .bak, tmp -> final. An unchanged catalog does
    // not rotate away the older backup just to update the fetch timestamp.
    bool same = false;
    if (fs::exists(path, ec)) {
        std::string oldRaw;
        Catalog oldCatalog;
        const bool validOld = readFile(path, oldRaw) && parse(oldRaw, oldCatalog);
        same = validOld && oldRaw == rawJson;
        if (same) {
            std::remove(tmp.c_str());
        } else if (validOld) {
            if (fs::exists(bak, ec) && std::remove(bak.c_str()) != 0) {
                std::remove(tmp.c_str());
                return false;
            }
            if (std::rename(path.c_str(), bak.c_str()) != 0) {
                std::remove(tmp.c_str());
                return false;
            }
        } else if (std::remove(path.c_str()) != 0) {
            // Never rotate a corrupt primary over a valid backup.
            std::remove(tmp.c_str());
            return false;
        }
    }
    if (!same && std::rename(tmp.c_str(), path.c_str()) != 0) {
        // Put the previous copy back so the cache is never left empty.
        if (fs::exists(bak, ec)) std::rename(bak.c_str(), path.c_str());
        std::remove(tmp.c_str());
        return false;
    }
    nlohmann::json meta;
    meta["fetchedAt"] = fetchedAtUnix;
    meta["revision"] = check.revision;
    const std::string metaPath = dir + "/meta.json";
    if (!writeFile(metaPath + ".tmp", meta.dump())) return true; // catalog is already safe
    std::remove(metaPath.c_str());
    if (std::rename((metaPath + ".tmp").c_str(), metaPath.c_str()) != 0)
        std::remove((metaPath + ".tmp").c_str());
    return true;
}

CatalogTransaction::CatalogTransaction(std::string dir, Commit commit)
    : m_dir(std::move(dir)), m_commit(std::move(commit)) {}

bool CatalogTransaction::save(const std::string& rawJson, std::int64_t fetchedAtUnix) {
    Catalog candidate;
    if (m_failed || !m_commit || !parse(rawJson, candidate)) return false;
    std::error_code ec;
    if (fs::exists(m_dir + "/catalog.pending", ec) || ec) { m_failed = true; return false; }
    Catalog current;
    std::string old;
    for (const char* name : {"/catalog.json", "/catalog.json.bak"}) {
        if (readFile(m_dir + name, old) && parse(old, current)) break;
        old.clear();
    }
    fs::create_directories(m_dir, ec);
    if (ec) return false;
    // A valid pending snapshot makes an interrupted publication select the old
    // catalog. The marker itself must be committed before rotation begins.
    if (!old.empty()) {
        if (!writeFile(m_dir + "/catalog.pending", old)) { m_failed = true; return false; }
        if (!m_commit()) { m_failed = true; return false; }
    }
    if (!saveCatalog(m_dir, rawJson, fetchedAtUnix) || !m_commit()) {
        m_failed = true;
        return false;
    }
    if (!old.empty()) {
        if (std::remove((m_dir + "/catalog.pending").c_str()) != 0) {
            m_failed = true;
            return false;
        }
        if (!m_commit()) {
            // Best-effort restoration for this process; after interruption the
            // filesystem may contain either the marker or the committed primary.
            writeFile(m_dir + "/catalog.pending", old);
            m_failed = true;
            return false;
        }
    }
    return true;
}

bool CatalogTransaction::recover() {
    if (!m_commit || !m_commit()) { m_failed = true; return false; }
    std::error_code ec;
    const std::string pending = m_dir + "/catalog.pending";
    if (fs::exists(pending, ec)) {
        const std::string primary = m_dir + "/catalog.json";
        std::string preserved, raw, bakRaw;
        Catalog parsedPending, parsedPrimary, parsedBak;
        const bool pendingValid = readFile(pending, preserved) && parse(preserved, parsedPending);
        const bool primaryValid = readFile(primary, raw) && parse(raw, parsedPrimary);
        if (!pendingValid) {
            // A torn marker means its write never completed, so rotation had
            // not begun and the primary/backup are untouched. Discard it only
            // when a valid catalog survives; otherwise fail closed.
            const bool bakValid = !primaryValid && readFile(m_dir + "/catalog.json.bak", bakRaw) &&
                                  parse(bakRaw, parsedBak);
            if ((!primaryValid && !bakValid) || std::remove(pending.c_str()) != 0 || !m_commit()) {
                m_failed = true;
                return false;
            }
        } else {
            if (!primaryValid) {
                // The marker holds the last known good catalog and publication
                // left no valid primary: restore it durably before dropping
                // the marker. The backup is left untouched.
                const std::string tmp = primary + ".tmp";
                std::string verify;
                Catalog verified;
                if (!writeFile(tmp, preserved)) { m_failed = true; return false; }
                if (!readFile(tmp, verify) || verify != preserved || !parse(verify, verified) ||
                    (fs::exists(primary, ec) && std::remove(primary.c_str()) != 0) ||
                    std::rename(tmp.c_str(), primary.c_str()) != 0) {
                    std::remove(tmp.c_str());
                    m_failed = true;
                    return false;
                }
                // The restored primary must be durable before the marker goes.
                if (!m_commit()) { m_failed = true; return false; }
            }
            if (std::remove(pending.c_str()) != 0) { m_failed = true; return false; }
            if (!m_commit()) {
                writeFile(pending, preserved);
                m_failed = true;
                return false;
            }
        }
    } else if (ec) { m_failed = true; return false; }
    m_failed = false;
    return true;
}

bool loadCatalog(const std::string& dir, Catalog& out, std::int64_t* fetchedAtUnix) {
    for (const char* name : {"/catalog.pending", "/catalog.json", "/catalog.json.bak"}) {
        std::string raw;
        Catalog parsed;
        if (readFile(dir + name, raw) && parse(raw, parsed)) {
            out = std::move(parsed);
            if (fetchedAtUnix) {
                *fetchedAtUnix = 0;
                std::string metaRaw;
                // Metadata describes the primary snapshot only, never a
                // recovered backup, whose fetch time is unknown.
                if (std::string(name) == "/catalog.json" && readFile(dir + "/meta.json", metaRaw)) {
                    try {
                        const auto meta = nlohmann::json::parse(metaRaw);
                        if (meta.value("revision", std::string{}) == out.revision &&
                            meta.contains("fetchedAt") && meta["fetchedAt"].is_number_integer())
                            *fetchedAtUnix = meta["fetchedAt"].get<std::int64_t>();
                    } catch (...) {}
                }
            }
            return true;
        }
    }
    return false;
}

bool loadBackupCatalog(const std::string& dir, Catalog& out) {
    std::string raw;
    Catalog parsed;
    if (!readFile(dir + "/catalog.json.bak", raw) || !parse(raw, parsed))
        return false;
    out = std::move(parsed);
    return true;
}

bool RefreshPolicy::shouldFetch(std::int64_t now, bool manual) const {
    if (manual)
        return !m_everAttempted || now - m_lastAttempt >= kManualMinGapSeconds;
    if (now < m_nextAllowed) return false;                       // failure back-off
    return !m_everFetched || now - m_lastSuccess >= kTtlSeconds; // stale or never loaded
}

void RefreshPolicy::onSuccess(std::int64_t now) {
    m_everFetched = true;
    m_everAttempted = true;
    m_lastSuccess = now;
    m_lastAttempt = now;
    m_failures = 0;
    m_nextAllowed = 0;
}

void RefreshPolicy::onFailure(std::int64_t now) {
    m_everAttempted = true;
    m_lastAttempt = now;
    ++m_failures;
    std::int64_t delay = kBackoffStartSeconds;
    for (int i = 1; i < m_failures && delay < kBackoffMaxSeconds; ++i) delay *= 2;
    m_nextAllowed = now + std::min(delay, kBackoffMaxSeconds);
}

} // namespace themeshop::banners
