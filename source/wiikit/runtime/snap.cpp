// wiikit runtime — snapshots of the running game: when, and the file (snap.h says what they are).
#include "part.h"
#include "snap.h"
#include "slow.h"
#ifdef __ANDROID__
#include <sys/resource.h>
#endif
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#ifndef _WIN32
#include <unistd.h>
#endif

namespace {

// ---- the file --------------------------------------------------------------------------------
// "WKSNAP1\n", u32 version, info (u32 length, text); then blocks {u32 plain, u32 packed (= plain: as it is), u64 sum of
// the plain bytes, bytes}, closed by {0, blocks, sum of the sums}. The plain bytes are sections {u32 tag, u32 size, bytes}.
constexpr char kMagic[8] = {'W', 'K', 'S', 'N', 'A', 'P', '1', '\n'};
constexpr uint32_t kVersion = 1;
constexpr size_t kBlock = 1u << 20;
constexpr uint32_t tag(const char (&t)[5]) { return (uint32_t)t[0] | (uint32_t)t[1] << 8 | (uint32_t)t[2] << 16 | (uint32_t)t[3] << 24; }
struct Region { uint32_t tag, base, size; };
constexpr Region kRegions[] = {{tag("MEM1"), 0x80000000u, 0x01800000u}, {tag("MEM2"), 0x90000000u, 0x04000000u}, {tag("LC__"), 0xE0000000u, 0x4000u}};

uint64_t sum(const uint8_t* p, size_t n) {
    uint64_t h = 0x9E3779B97F4A7C15ull ^ n;
    for (; n >= 8; p += 8, n -= 8) {
        uint64_t w;
        std::memcpy(&w, p, 8);
        h = (h ^ w) * 0xFF51AFD7ED558CCDull;
        h ^= h >> 29;
    }
    for (; n; ++p, --n) h = (h ^ *p) * 0x100000001B3ull;
    return h;
}

// A small LZ packer (LZ4's idea: a byte with two lengths, literals, a distance): the memory of a game is half zeros
// and copies, and it must cost the game no time.
void put_len(std::vector<uint8_t>& o, size_t n) { for (; n >= 255; n -= 255) o.push_back(255); o.push_back((uint8_t)n); }
void pack(const uint8_t* s, size_t n, std::vector<uint8_t>& o) {
    std::vector<uint32_t> last(1u << 14, 0);           // position + 1
    o.clear();
    auto r32 = [&](size_t i) { uint32_t v; std::memcpy(&v, s + i, 4); return v; };
    size_t lit = 0, i = 0, miss = 0;
    auto emit = [&](size_t end, size_t len, size_t dist) {
        const size_t l = end - lit, m = len ? len - 4 : 0;
        o.push_back((uint8_t)(std::min<size_t>(l, 15) << 4 | std::min<size_t>(m, 15)));
        if (l >= 15) put_len(o, l - 15);
        o.insert(o.end(), s + lit, s + end);
        if (!len) return;
        o.push_back((uint8_t)dist);
        o.push_back((uint8_t)(dist >> 8));
        if (m >= 15) put_len(o, m - 15);
    };
    while (i + 12 < n) {
        const uint32_t v = r32(i), k = v * 2654435761u >> 18;
        const size_t was = last[k];
        last[k] = (uint32_t)i + 1;
        if (!was || i - (was - 1) > 65535 || r32(was - 1) != v) { i += 1 + (miss++ >> 6); continue; }
        size_t from = was - 1, len = 4;
        while (i + len + 8 < n && s[from + len] == s[i + len]) ++len;
        emit(i, len, i - from);
        i += len;
        lit = i;
        miss = 0;
    }
    emit(n, 0, 0);
}
bool unpack(const uint8_t* s, size_t n, uint8_t* d, size_t want) {
    const uint8_t* e = s + n;
    size_t at = 0;
    auto len = [&](size_t l, bool& ok) { if (l == 15) for (;;) { if (s >= e) { ok = false; return l; } uint8_t b = *s++; l += b; if (b != 255) break; } return l; };
    bool ok = true;
    while (s < e) {
        const uint8_t t = *s++;
        const size_t l = len(t >> 4, ok);
        if (!ok || l > (size_t)(e - s) || l > want - at) return false;
        std::memcpy(d + at, s, l);
        s += l;
        at += l;
        if (s == e) break;
        if (e - s < 2) return false;
        const size_t dist = s[0] | (size_t)s[1] << 8;
        s += 2;
        const size_t m = len(t & 15, ok) + 4;
        if (!ok || !dist || dist > at || m > want - at) return false;
        for (size_t k = 0; k < m; ++k, ++at) d[at] = d[at - dist];
    }
    return at == want;
}

struct File {
    FILE* f;
    File(const std::string& p, const char* how) : f(std::fopen(p.c_str(), how)) {}
    ~File() { if (f) std::fclose(f); }
    bool put(const void* p, size_t n) { return f && std::fwrite(p, 1, n, f) == n; }
    bool get(void* p, size_t n) { return f && std::fread(p, 1, n, f) == n; }
};

// One of the port's own is under way (`aside`), and the player waits (`wanted`): it is given up at once.
std::atomic<bool> g_aside{false}, g_wanted{false}, g_drop{false};
bool give_way() { return g_aside && g_wanted; }

bool write_file(const std::string& path, const std::string& info, const std::vector<uint8_t>& plain) {
    File f(path, "wb");
    uint32_t v = kVersion, n = (uint32_t)info.size();
    bool ok = f.put(kMagic, 8) && f.put(&v, 4) && f.put(&n, 4) && f.put(info.data(), n);
    std::vector<uint8_t> small;
    uint64_t all = 0;
    uint32_t blocks = 0;
    for (size_t at = 0; ok && at < plain.size(); at += kBlock, ++blocks) {
        if (give_way()) return false;
        const size_t len = std::min(kBlock, plain.size() - at);
        pack(plain.data() + at, len, small);
        const bool as_is = small.size() >= len;
        const uint32_t h[2] = {(uint32_t)len, as_is ? (uint32_t)len : (uint32_t)small.size()};
        const uint64_t k = sum(plain.data() + at, len);
        all = (all ^ k) * 0x100000001B3ull;
        ok = f.put(h, 8) && f.put(&k, 8) && f.put(as_is ? plain.data() + at : small.data(), h[1]);
    }
    const uint32_t h[2] = {0, blocks};
    ok = ok && f.put(h, 8) && f.put(&all, 8) && !std::fflush(f.f);
#ifndef _WIN32
    ok = ok && !fsync(fileno(f.f));
#endif
    return ok;
}
bool read_head(File& f, std::string& info, std::string& why) {
    char m[8];
    uint32_t v = 0, n = 0;
    if (!f.f) { why = "the file is not there"; return false; }
    if (!f.get(m, 8) || std::memcmp(m, kMagic, 8) || !f.get(&v, 4) || !f.get(&n, 4) || n > 65536) { why = "the file is damaged"; return false; }
    if (v != kVersion) { why = "it was made by a version of this program that keeps them differently"; return false; }
    info.resize(n);
    if (!f.get(info.data(), n)) { why = "the file is damaged"; return false; }
    return true;
}
bool read_file(const std::string& path, std::vector<uint8_t>& plain, std::string& why, bool keep = true) {
    File f(path, "rb");
    std::string info;
    if (!read_head(f, info, why)) return false;
    why = "the file is damaged";
    plain.clear();
    if (keep) plain.reserve(96u << 20);
    std::vector<uint8_t> small, big;
    uint64_t all = 0;
    for (uint32_t blocks = 0;; ++blocks) {
        uint32_t h[2];
        uint64_t k;
        if (!keep && give_way()) return false;
        if (!f.get(h, 8) || !f.get(&k, 8)) return false;
        if (!h[0]) { if (h[1] != blocks || k != all) return false; why.clear(); return true; }
        if (h[0] > kBlock || h[1] > h[0]) return false;
        small.resize(h[1]);
        if (!f.get(small.data(), h[1])) return false;
        if (h[1] == h[0]) big = small;
        else { big.resize(h[0]); if (!unpack(small.data(), h[1], big.data(), h[0])) return false; }
        if (sum(big.data(), h[0]) != k) return false;
        all = (all ^ k) * 0x100000001B3ull;
        if (keep) plain.insert(plain.end(), big.begin(), big.end());
    }
}
// Beside it first, read back, and only then under its name: a crash or a full disk leaves the old one or none.
bool keep_file(const std::string& path, const std::string& info, const std::vector<uint8_t>& plain, std::string& why) {
    const std::string tmp = path + ".tmp";
    std::vector<uint8_t> none;
    std::error_code ec;
    if (!write_file(tmp, info, plain)) why = "it could not be written (is there room?)";
    else if (read_file(tmp, none, why, false)) {
        std::filesystem::rename(tmp, path, ec);
        if (!ec) return true;
        why = "the file could not be put in its place";
    }
    if (give_way()) why = "the player saved or loaded";
    std::filesystem::remove(tmp, ec);
    return false;
}

// ---- what is asked for -----------------------------------------------------------------------
struct Asked { bool load = false; std::string path, before, info; std::vector<uint8_t> plain; int waited = 0; void (*aside)(bool, const std::string&) = nullptr; std::function<void()> first; };
std::mutex g_mx;
std::unique_ptr<Asked> g_asked;                       // ready for the next moment
std::atomic<bool> g_ready{false}, g_busy{false};
SnapTold g_told = nullptr;
void (*g_layer)(Snap&) = nullptr;
std::vector<uint8_t> g_image;                          // the plain bytes of a save; kept, so that its pages are there the next time

void tell(const Asked& a, bool ok, const std::string& why) {
    rt_log("snap: %s %s: %s%s", a.load ? "load" : "save", a.path.c_str(), ok ? "done" : "no: ", ok ? "" : why.c_str());
    if (a.aside) { g_aside = false; g_busy = false; a.aside(ok, why); return; }
    g_busy = false;
    if (g_told) g_told(a.load ? "load" : "save", a.path, ok, why);
}
void ready(std::unique_ptr<Asked> a) {
    std::lock_guard<std::mutex> lk(g_mx);
    g_asked = std::move(a);
    g_ready = true;
}

void section(std::vector<uint8_t>& o, uint32_t t, const void* p, size_t n) {
    const uint32_t h[2] = {t, (uint32_t)n};
    const size_t at = o.size();
    o.resize(at + 8 + n);
    std::memcpy(&o[at], h, 8);
    if (n) std::memcpy(&o[at + 8], p, n);
}
const uint8_t* find(const std::vector<uint8_t>& o, uint32_t t, size_t& n) {
    for (size_t at = 0; at + 8 <= o.size();) {
        uint32_t h[2];
        std::memcpy(h, &o[at], 8);
        if (at + 8 + h[1] > o.size()) break;
        if (h[0] == t) { n = h[1]; return &o[at + 8]; }
        at += 8 + (size_t)h[1];
    }
    return nullptr;
}

struct Part { uint32_t t; void (*fn)(Snap&); };
const Part kParts[] = {{tag("HW__"), hw_snap}, {tag("IOS_"), ios_snap}, {tag("GX__"), gx_snap}, {tag("WPAD"), wpad_snap}, {tag("AX__"), ax_snap},
                       {tag("GAME"), [](Snap& s) { if (g_layer) g_layer(s); }}};

// into the image: what RAM would hold of the pictures that are only on the GPU
void put_copies(const std::vector<SnapCopy>& copies) {
    for (const SnapCopy& k : copies) {
        size_t at = 0, n;
        const uint8_t* p;
        if (k.addr < 0x01800000u) p = find(g_image, tag("MEM1"), n), at = k.addr;
        else p = find(g_image, tag("MEM2"), n), at = k.addr - 0x10000000u;
        if (p && at + k.bytes.size() <= n) std::memcpy(const_cast<uint8_t*>(p) + at, k.bytes.data(), k.bytes.size());
    }
}
// the devices' lock is held, the time stands still
void capture(PPCContext& c, const std::vector<SnapCopy>& copies) {
    g_image.clear();
    g_image.reserve(92u << 20);
    for (const Region& r : kRegions) section(g_image, r.tag, host(r.base), r.size);
    put_copies(copies);
    Snap os;
    os_snap(os, c);
    section(g_image, tag("OS__"), os.b.data(), os.b.size());
    for (const Part& p : kParts) {
        Snap s;
        p.fn(s);
        section(g_image, p.t, s.b.data(), s.b.size());
    }
}
bool whole(const std::vector<uint8_t>& o) {
    size_t n;
    for (const Region& r : kRegions) if (!find(o, r.tag, n) || n != r.size) return false;
    if (!find(o, tag("OS__"), n)) return false;
    for (const Part& p : kParts) if (!find(o, p.t, n)) return false;
    return true;
}
// ... and can this program go on from it?
bool fits(const std::vector<uint8_t>& o, std::string& why) {
    size_t n;
    if (!whole(o)) { why = "the file is not complete"; return false; }
    Snap os;
    const uint8_t* p = find(o, tag("OS__"), n);
    os.b.assign(p, p + n);
    os.in = true;
    struct Mem { const uint8_t *m1, *m2; } m{find(o, tag("MEM1"), n), find(o, tag("MEM2"), n)};
    return os_snap_fits(os, [](const void* image, uint32_t a) -> uint32_t {
        const Mem& m = *static_cast<const Mem*>(image);
        const uint8_t* b = a >= 0x80000000u && a < 0x817FFFFDu ? m.m1 + (a - 0x80000000u) : a >= 0x90000000u && a < 0x93FFFFFDu ? m.m2 + (a - 0x90000000u) : nullptr;
        return b ? (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3] : 0;
    }, &m, why);
}
void restore(const std::vector<uint8_t>& o, PPCContext& c) {
    size_t n;
    for (const Region& r : kRegions) std::memcpy(host(r.base), find(o, r.tag, n), r.size);
    auto part = [&](uint32_t t) { Snap s; const uint8_t* p = find(o, t, n); s.b.assign(p, p + n); s.in = true; return s; };
    Snap os = part(tag("OS__"));
    os_snap(os, c);
    for (const Part& p : kParts) { Snap s = part(p.t); p.fn(s); }
}

bool can(PPCContext& c, std::string& why) { return ios_snap_ready(why) && gx_snap_ready(why) && os_snap_ready(c, why); }

// WIIKIT_SNAPCOVER=FILE: the calls the game's threads wait in at every tenth frame's end that no snapshot could go on
// from, as they are found (for the recompiler's --resume)
void cover(PPCContext& c) {
    static const char* path = std::getenv("WIIKIT_SNAPCOVER");
    static int n = 0;
    if (!path || ++n % 10) return;
    static std::set<uint32_t> told;
    std::vector<uint32_t> all;
    os_snap_missing(c, all);
    for (uint32_t pc : all)
        if (told.insert(pc).second)
            if (File f(path, "ab"); f.f) std::fprintf(f.f, "%08X   # %s\n", pc, rt_name(pc).c_str());
}

}  // namespace

void (*ppc_resume_at(uint32_t pc))(PPCContext&, uint32_t) {
    const PPCResume *e = g_ppc_resumes + g_ppc_nresumes, *p = std::lower_bound(g_ppc_resumes, e, pc, [](const PPCResume& r, uint32_t a) { return r.pc < a; });
    return p != e && p->pc == pc ? p->fn : nullptr;
}

void snap_set_told(SnapTold told) { g_told = told; }
void snap_set_layer(void (*layer)(Snap&)) { g_layer = layer; }

std::string snap_info(const std::string& path) {
    File f(path, "rb");
    std::string info, why;
    return read_head(f, info, why) ? info : "";
}
// The player's, while one of the port's own is under way: done as soon as that is out of the way.
static bool after_aside(bool load, const std::string& path, std::function<void()> go) {
    if (!g_aside) return false;
    g_wanted = true;
    std::thread([=] {
        for (int i = 0; i < 1000 && g_busy.exchange(true); ++i) {
            if (i == 999) { g_wanted = false; if (g_told) g_told(load ? "load" : "save", path, false, "another one was under way"); return; }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            if (os_paused()) --i;                      // (it cannot end while the game stands still)
        }
        g_busy = false;
        g_wanted = false;
        go();
    }).detach();
    return true;
}
bool snap_save_aside(const std::string& path, const std::string& info, void (*told)(bool, const std::string&)) {
    if (g_busy.exchange(true)) return false;
    g_drop = false;
    g_aside = true;
    auto a = std::make_unique<Asked>();
    a->path = path;
    a->info = info;
    a->aside = told;
    ready(std::move(a));
    return true;
}
void snap_aside_drop() { g_drop = true; }
bool snap_save(const std::string& path, const std::string& info) {
    if (g_busy.exchange(true)) return after_aside(false, path, [=] { snap_save(path, info); });
    auto a = std::make_unique<Asked>();
    a->path = path;
    a->info = info;
    ready(std::move(a));
    return true;
}
bool snap_load(const std::string& path, const std::string& before, const std::string& info) { return snap_load_with(path, before, info, nullptr); }
bool snap_load_with(const std::string& path, const std::string& before, const std::string& info, std::function<void()> first) {
    if (g_busy.exchange(true)) return after_aside(true, path, [=] { snap_load_with(path, before, info, first); });
    std::thread([=] {
        auto a = std::make_unique<Asked>();
        a->load = true;
        a->path = path;
        a->before = before;
        a->first = first;
        a->info = info;
        std::string why;
        if (!read_file(path, a->plain, why)) tell(*a, false, why);
        else if (!fits(a->plain, why)) tell(*a, false, why);
        else ready(std::move(a));
    }).detach();
    return true;
}

void snap_point(PPCContext& c, const char* refuse) {
    cover(c);
    static const bool dff = std::getenv("WIIKIT_SET") != nullptr;
    if (dff) gx_dff("");
    if (!g_ready.load(std::memory_order_relaxed) || os_paused()) return;
    std::unique_ptr<Asked> a;
    { std::lock_guard<std::mutex> lk(g_mx); a = std::move(g_asked); g_ready = false; }
    if (!a) return;
    if (a->load && a->first && a->before.empty()) refuse = nullptr;
    std::string why;
    auto later = [&] {                                 // no moment for it: tried again at the next frames' ends, for three seconds
        if (refuse) { tell(*a, false, refuse); return; }
        if (a->aside && g_wanted) { tell(*a, false, "the player saved or loaded"); return; }
        if (++a->waited < 90) { ready(std::move(a)); return; }
        if (why.find("   # ") != std::string::npos) why = "the game is in a part that cannot be kept yet (" + why.substr(0, 8) + ")";
        tell(*a, false, why);
    };
    if (a->aside && g_drop) { tell(*a, false, "there was no time for it"); return; }
    if (refuse || !can(c, why)) { later(); return; }
    const auto t0 = std::chrono::steady_clock::now();
    const bool keep = !a->load || !a->before.empty();
    std::vector<SnapCopy> copies;
    std::function<void(std::vector<SnapCopy>&)> rest;
    if (!a->load) rest = gx_snap_ask();                // (the game goes on; whoever writes the file waits for them)
    else if (keep) gx_snap_copies(copies);             // (waits for the renderer, taking interrupts)
    const auto t1 = std::chrono::steady_clock::now();
    if (!can(c, why) || !os_snap_hold(true)) { later(); return; }
    bool ok = false;
    hw_run_locked([&] {
        ok = ios_snap_ready(why);
        if (ok) audio_break();
        if (ok && keep) capture(c, copies);
    });
    const auto ms = [](auto d) { return std::chrono::duration<double, std::milli>(d).count(); };
    if (!ok) { os_snap_hold(false); later(); return; }
    if (!a->load) {
        os_snap_hold(false);
        slow_own();
        rt_log("snap: taken in %.1f ms, and %.1f ms to ask for the pictures from the GPU", ms(std::chrono::steady_clock::now() - t1), ms(t1 - t0));
        std::thread([b = std::shared_ptr<Asked>(std::move(a)), rest] {
            std::string no;
#ifdef __ANDROID__
            if (b->aside) setpriority(PRIO_PROCESS, (id_t)gettid(), 10);
#endif
            const auto t = std::chrono::steady_clock::now();
            std::vector<SnapCopy> late;
            rest(late);
            put_copies(late);
            const auto t2 = std::chrono::steady_clock::now();
            if (b->aside && g_drop) { tell(*b, false, "there was no time for it"); return; }
            const bool kept = keep_file(b->path, b->info, g_image, no);
            rt_log("snap: %zu pictures came %.1f ms later; written in %.0f ms", late.size(), std::chrono::duration<double, std::milli>(t2 - t).count(), std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t2).count());
            tell(*b, kept, no);
        }).detach();
        return;
    }
    if (keep && !keep_file(a->before, a->info, g_image, why)) {    // the game stands still while it is written
        os_snap_hold(false);
        tell(*a, false, "the present state could not be kept: " + why);
        return;
    }
    os_snap_end_threads();
    hw_run_locked([&] { audio_break(); if (a->first) a->first(); restore(a->plain, c); });
    os_snap_hold(false);
    slow_break("a load", 4);
    rt_log("snap: loaded in %.1f ms", ms(std::chrono::steady_clock::now() - t0));
    tell(*a, true, "");
    a.reset();
    os_snap_leave();
}