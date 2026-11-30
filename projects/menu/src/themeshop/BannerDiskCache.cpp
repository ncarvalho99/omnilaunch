#include "BannerDiskCache.hpp"
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>

namespace themeshop::bannercache {
namespace {
namespace fs = std::filesystem;
constexpr std::size_t headerSize = 32;
constexpr std::uint64_t hashSeed = 1469598103934665603ull;
constexpr std::uint8_t magic[8] = {'O','B','A','N','N','E','R','1'};
std::uint64_t hashUpdate(std::uint64_t h, const std::uint8_t* p, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}
std::uint64_t hash(const std::uint8_t* p, std::size_t n) { return hashUpdate(hashSeed, p, n); }
void put(std::uint8_t* p, std::uint64_t n) { for (int i=0;i<8;++i) p[i]=static_cast<std::uint8_t>(n>>(8*i)); }
std::uint64_t get(const std::uint8_t* p) { std::uint64_t n=0; for(int i=0;i<8;++i) n |= std::uint64_t(p[i])<<(8*i); return n; }
std::uint64_t addSat(std::uint64_t a, std::uint64_t b) { return b > UINT64_MAX - a ? UINT64_MAX : a + b; }

struct Slot {
    std::string path; std::uint64_t seq = 0; std::uint64_t size = 0;
    std::vector<std::uint8_t> data;
    bool structural = false; // header, length and checksum are consistent
    bool valid = false;      // structural and accepted by the validator
};
// Reads one slot with a single payload buffer. With wantData=false the checksum
// is streamed and nothing is retained (structural check only, no validator).
Slot readSlot(const std::string& path, std::uint64_t max, const Cache::Validator& validate, bool wantData = true) {
    Slot s; s.path = path;
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return s;
    const auto length = f.tellg();
    if (length < static_cast<std::streamoff>(headerSize)) return s;
    const auto total = static_cast<std::uint64_t>(length);
    const auto payload = total - headerSize;
    if (payload > max) return s;
    f.seekg(0);
    std::uint8_t hdr[headerSize];
    if (!f.read(reinterpret_cast<char*>(hdr), static_cast<std::streamsize>(headerSize))) return s;
    if (!std::equal(magic, magic+8, hdr) || get(hdr+16) != payload) return s;
    const auto seq = get(hdr+8); if (!seq) return s;
    const auto expect = get(hdr+24);
    if (wantData) {
        s.data.resize(static_cast<std::size_t>(payload));
        if (payload && !f.read(reinterpret_cast<char*>(s.data.data()), static_cast<std::streamsize>(payload))) { s.data.clear(); return s; }
        if (hash(s.data.data(), s.data.size()) != expect) { s.data.clear(); return s; }
    } else {
        std::uint8_t buf[16384]; std::uint64_t left = payload, h = hashSeed;
        while (left) {
            const auto n = static_cast<std::size_t>(std::min<std::uint64_t>(left, sizeof(buf)));
            if (!f.read(reinterpret_cast<char*>(buf), static_cast<std::streamsize>(n))) return s;
            h = hashUpdate(h, buf, n); left -= n;
        }
        if (h != expect) return s;
    }
    s.seq = seq; s.size = total; s.structural = true;
    s.valid = wantData && validate && validate(s.data);
    return s;
}
// Cheap header-only look used to order slots and to classify files by size.
struct Head { bool sane = false; std::uint64_t seq = 0; };
Head peek(const std::string& path, std::uint64_t max) {
    Head h; std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return h;
    const auto length = f.tellg();
    if (length < static_cast<std::streamoff>(headerSize)) return h;
    const auto payload = static_cast<std::uint64_t>(length) - headerSize;
    if (payload > max) return h;
    f.seekg(0); std::uint8_t hdr[headerSize];
    if (!f.read(reinterpret_cast<char*>(hdr), static_cast<std::streamsize>(headerSize))) return h;
    if (!std::equal(magic, magic+8, hdr) || get(hdr+16) != payload || !get(hdr+8)) return h;
    h.sane = true; h.seq = get(hdr+8); return h;
}
// Newest fully valid slot of a key (ties prefer .0). Only the slots actually
// needed are read; an older slot is not touched once a newer one validates.
bool findActive(const std::string& base, std::uint64_t max, const Cache::Validator& validate,
                const std::vector<std::string>& rejected, Slot& out) {
    std::vector<std::pair<std::string, std::uint64_t>> order;
    for (const char* suffix : {".0", ".1"}) {
        auto path = base + suffix;
        if (std::find(rejected.begin(), rejected.end(), path) != rejected.end()) continue;
        auto h = peek(path, max);
        if (h.sane) order.emplace_back(std::move(path), h.seq);
    }
    std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    for (const auto& c : order) {
        Slot s = readSlot(c.first, max, validate);
        if (s.valid) { out = std::move(s); return true; }
    }
    return false;
}

struct File {
    fs::path path; std::uint64_t size = 0; fs::file_time_type time;
    std::string key; int slot = -1; bool tmp = false; bool gone = false;
};
bool scan(const std::string& dir, std::vector<File>& files, std::uint64_t& total) {
    total = 0; files.clear(); std::error_code ec;
    fs::directory_iterator it(dir, ec), end; if (ec) return false;
    for (; it != end; it.increment(ec)) {
        if (ec) return false;
        auto regular = it->is_regular_file(ec); if (ec) return false; if (!regular) continue;
        auto sz = it->file_size(ec); if (ec || sz > UINT64_MAX - total) return false;
        auto t = it->last_write_time(ec); if (ec) return false;
        File f; f.path = it->path(); f.size = sz; f.time = t;
        const auto name = f.path.filename().string();
        if (name.size() > 4 && name.compare(name.size()-4, 4, ".tmp") == 0) f.tmp = true;
        else if (name.size() > 2 && name[name.size()-2] == '.' && (name.back() == '0' || name.back() == '1')) {
            f.key = name.substr(0, name.size()-2); f.slot = name.back() - '0';
        }
        files.push_back(std::move(f)); total += sz;
    }
    return !ec;
}
bool removeFile(File& f, std::uint64_t& total) {
    std::error_code ec; fs::remove(f.path, ec); if (ec) return false;
    f.gone = true; total = total >= f.size ? total - f.size : 0; return true;
}
bool removeTemps(std::vector<File>& files, std::uint64_t& total) {
    for (auto& f : files) if (f.tmp && !f.gone && !removeFile(f, total)) return false;
    return true;
}

struct Pins {
    const std::unordered_set<std::string>& required;
    const std::unordered_set<std::string>& retirable;
    const std::string& self; // key being stored: required for the duration of the call
    const std::vector<std::string>& rejected; // slots whose publication failed to commit
    // 2 = required, 1 = retirable, 0 = unpinned
    int tier(const std::string& key) const {
        if (key.empty()) return 0;
        if (key == self || required.count(key)) return 2;
        return retirable.count(key) ? 1 : 0;
    }
};
struct Group { std::vector<std::size_t> idx; std::ptrdiff_t active = -1; bool verified = false; int tier = 0; };
std::ptrdiff_t pickActive(const std::vector<File>& files, const std::vector<std::size_t>& idx, std::uint64_t max,
                          const std::vector<std::string>& rejected) {
    std::ptrdiff_t best = -1; std::uint64_t bestSeq = 0;
    for (auto i : idx) {
        // A rejected slot is not the active generation, so its older sibling is
        // the real fallback and must not be reclaimed in its favour.
        if (std::find(rejected.begin(), rejected.end(), files[i].path.string()) != rejected.end()) continue;
        auto h = peek(files[i].path.string(), max); if (!h.sane) continue;
        if (best < 0 || h.seq > bestSeq ||
            (h.seq == bestSeq && files[i].slot < files[static_cast<std::size_t>(best)].slot)) {
            best = static_cast<std::ptrdiff_t>(i); bestSeq = h.seq;
        }
    }
    return best;
}
std::map<std::string, Group> groupPinned(const std::vector<File>& files, const Pins& pins, std::uint64_t max) {
    std::map<std::string, Group> groups;
    for (std::size_t i = 0; i < files.size(); ++i) {
        if (files[i].gone || files[i].key.empty()) continue;
        const int t = pins.tier(files[i].key); if (!t) continue;
        auto& g = groups[files[i].key]; g.idx.push_back(i); g.tier = t;
    }
    for (auto& [key, g] : groups) { g.active = pickActive(files, g.idx, max, pins.rejected); if (key == pins.self) g.verified = true; }
    return groups;
}
// Bytes held by the active slot of every required key other than `self`.
std::uint64_t requiredActiveBytes(const std::vector<File>& files, const Pins& pins, std::uint64_t max) {
    std::uint64_t sum = 0;
    for (const auto& [key, g] : groupPinned(files, pins, max))
        if (g.tier == 2 && key != pins.self && g.active >= 0)
            sum = addSat(sum, files[static_cast<std::size_t>(g.active)].size);
    return sum;
}
// Reclaim order: (1) unpinned files, (2) inactive slots of pinned keys,
// (3) every slot of retirable keys. A required key's active slot is never removed.
bool reclaim(std::vector<File>& files, std::uint64_t& total, std::uint64_t target, const Pins& pins, std::uint64_t max) {
    if (total <= target) return true;
    auto byAge = [&](auto& v, auto time) {
        std::stable_sort(v.begin(), v.end(), [&](const auto& a, const auto& b) { return time(a) < time(b); });
    };
    std::vector<std::size_t> v;
    for (std::size_t i = 0; i < files.size(); ++i)
        if (!files[i].gone && pins.tier(files[i].key) == 0) v.push_back(i);
    byAge(v, [&](std::size_t i) { return files[i].time; });
    for (auto i : v) { if (total <= target) return true; if (!removeFile(files[i], total)) return false; }

    auto groups = groupPinned(files, pins, max);
    std::vector<std::pair<std::size_t, Group*>> inactive;
    for (auto& [key, g] : groups)
        for (auto i : g.idx) if (static_cast<std::ptrdiff_t>(i) != g.active) inactive.emplace_back(i, &g);
    byAge(inactive, [&](const auto& c) { return files[c.first].time; });
    for (auto& [i, g] : inactive) {
        if (total <= target) return true;
        if (files[i].gone) continue;
        if (g->active >= 0 && !g->verified) {
            // Only drop the older slot if the newer one is intact; otherwise the
            // older slot is the real fallback and the damaged one is garbage.
            g->verified = true;
            auto& act = files[static_cast<std::size_t>(g->active)];
            if (!readSlot(act.path.string(), max, {}, false).structural) {
                if (!removeFile(act, total)) return false;
                g->active = static_cast<std::ptrdiff_t>(i);
                continue;
            }
        }
        if (!removeFile(files[i], total)) return false;
    }

    std::vector<std::size_t> last;
    for (auto& [key, g] : groups) if (g.tier == 1) for (auto i : g.idx) if (!files[i].gone) last.push_back(i);
    byAge(last, [&](std::size_t i) { return files[i].time; });
    for (auto i : last) { if (total <= target) return true; if (!removeFile(files[i], total)) return false; }
    return true;
}
}
Cache::Cache(std::string directory, Validator validator, Commit commit, std::uint64_t nominalBytes, std::uint64_t candidateBytes)
    : directory_(std::move(directory)), validator_(std::move(validator)), commit_(std::move(commit)), nominal_(nominalBytes), candidate_(candidateBytes) {
    if(!commit_) commit_=[](const std::string& a,const std::string& b){return std::rename(a.c_str(),b.c_str())==0;};
}
std::string Cache::keyFor(const std::string& url,const std::string& token) {
    auto s=url+"|"+token; auto h=hash(reinterpret_cast<const std::uint8_t*>(s.data()),s.size());
    char buf[17]; std::snprintf(buf,sizeof(buf),"%016llx",static_cast<unsigned long long>(h)); return buf;
}
void Cache::protect(const std::vector<Key>& required, const std::vector<Key>& retirable) {
    std::lock_guard<std::mutex> lock(mutex_); required_.clear(); retirable_.clear();
    for(const auto& e:required) required_.insert(keyFor(e.first,e.second));
    for(const auto& e:retirable) { auto k=keyFor(e.first,e.second); if(!required_.count(k)) retirable_.insert(std::move(k)); }
}
bool Cache::load(const std::string& url,const std::string& token,std::vector<std::uint8_t>& out) {
    std::lock_guard<std::mutex> lock(mutex_);
    Slot s; if(!findActive(directory_+"/"+keyFor(url,token),candidate_,validator_,rejected_,s)) return false;
    out=std::move(s.data);
    return true;
}
bool Cache::cleanup() {
    std::lock_guard<std::mutex> lock(mutex_); std::error_code ec; fs::create_directories(directory_,ec); if(ec) return false;
    std::vector<File> files; std::uint64_t total; if(!scan(directory_,files,total)) return false;
    if(!removeTemps(files,total)) return false;
    const std::string none; Pins pins{required_,retirable_,none,rejected_};
    return reclaim(files,total,nominal_,pins,candidate_);
}
bool Cache::store(const std::string& url,const std::string& token,const std::vector<std::uint8_t>& bytes) {
    if(!validator_ || bytes.empty() || candidate_<=headerSize || bytes.size()>candidate_-headerSize || !validator_(bytes)) return false;
    std::lock_guard<std::mutex> lock(mutex_); std::error_code ec; fs::create_directories(directory_,ec); if(ec) return false;
    const auto key=keyFor(url,token); const auto base=directory_+"/"+key, tmp=base+".tmp";
    Slot active; const bool haveActive=findActive(base,candidate_,validator_,rejected_,active);
    if(haveActive && active.data==bytes) return true;
    // A slot can fail findActive only because the validator or a read failed
    // transiently, while its bytes are still intact. Classify both slots by
    // structure alone so the only usable copy is never chosen as the target.
    const Slot s0=readSlot(base+".0",candidate_,{},false), s1=readSlot(base+".1",candidate_,{},false);
    const std::uint64_t maxSeq=std::max(s0.structural?s0.seq:0, s1.structural?s1.seq:0);
    if(maxSeq==UINT64_MAX) return false;
    std::string dest;
    if(haveActive) dest = active.path==base+".0" ? base+".1" : base+".0";
    else if(s0.structural && !s1.structural) dest=base+".1";
    else if(s1.structural && !s0.structural) dest=base+".0";
    else if(s0.structural && s1.structural) dest = s0.seq<=s1.seq ? base+".0" : base+".1";
    else dest=base+".0";
    const std::uint64_t seq=maxSeq+1, activeBytes=haveActive?active.size:0;
    active=Slot{}; // release the old payload before building the new file
    // The inactive generation and any stale temp are never needed: drop them first.
    for(const auto& p:{dest,tmp}) { ec.clear(); if(fs::exists(p,ec)) {if(ec || !fs::remove(p,ec) || ec) return false;} else if(ec) return false; }
    std::vector<File> files; std::uint64_t total; if(!scan(directory_,files,total)) return false;
    if(!removeTemps(files,total)) return false;
    const auto need=static_cast<std::uint64_t>(bytes.size())+headerSize;
    Pins pins{required_,retirable_,key,rejected_};
    // Admission is recomputed on every store; nothing is remembered between calls.
    // After commit the superseded slot is reclaimable, so the steady footprint is
    // others+need. It must fit the nominal budget, or at least not exceed the
    // footprint this key already holds (legacy/shrunk budget): the allowance is
    // derived from the live state and can never grow across retries.
    const auto others=requiredActiveBytes(files,pins,candidate_);
    if(addSat(others,need) > std::max(nominal_,addSat(others,activeBytes))) return false;
    // Everything reclaimable goes first. If the target is still unmet, the only
    // excess is the old active slot, which stays until the new one is committed
    // (transient overshoot <= one candidate) and is reclaimed right afterwards.
    if(!reclaim(files,total,nominal_>need?nominal_-need:0,pins,candidate_)) return false;
    std::uint8_t hdr[headerSize]; std::copy(magic,magic+8,hdr);
    put(hdr+8,seq); put(hdr+16,bytes.size()); put(hdr+24,hash(bytes.data(),bytes.size()));
    FILE* f=std::fopen(tmp.c_str(),"wb"); if(!f) return false;
    bool ok=std::fwrite(hdr,1,headerSize,f)==headerSize && std::fwrite(bytes.data(),1,bytes.size(),f)==bytes.size() && std::fflush(f)==0;
    if(std::fclose(f)!=0) ok=false;
    {
        auto verify=readSlot(tmp,candidate_,validator_);
        if(!ok || !verify.valid || verify.seq!=seq || verify.data!=bytes) {std::remove(tmp.c_str()); return false;}
    }
    if(std::find(rejected_.begin(),rejected_.end(),dest)==rejected_.end()) rejected_.push_back(dest);
    if(!commit_(tmp,dest)) { std::remove(tmp.c_str()); return false; }
    auto committed=readSlot(dest,candidate_,validator_); if(!committed.valid || committed.seq!=seq || committed.data!=bytes) return false;
    rejected_.erase(std::remove(rejected_.begin(),rejected_.end(),dest),rejected_.end());
    // Best effort: the superseded slot is now inactive; bring the directory back
    // under budget. A failure here does not undo the committed generation.
    files.clear();
    if(scan(directory_,files,total)) reclaim(files,total,nominal_,pins,candidate_);
    return true;
}
}
