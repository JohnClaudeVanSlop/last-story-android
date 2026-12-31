// wiikit runtime — the part every build shares: guest memory pointer, the
// address -> function dispatch, hooks, the address space above 0xC0000000,
// symbol names and crash reports.
#include "rt.h"
#include <thread>
#include <atomic>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <vector>

#include "part.h"
#ifdef WIIKIT_SPLIT
#include <dlfcn.h>
const GamePart* g_part = nullptr;
std::string part_load(const std::string& file) {
    if (g_part) return {};
    void* lib = dlopen(file.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!lib) { const char* why = dlerror(); return why ? why : "it cannot be loaded"; }
    auto* p = static_cast<const GamePart*>(dlsym(lib, "wiikit_game_part"));
    if (!p) return "it is no game part";
    if (p->version != GAME_PART) return "it was made by another version of the app";
    g_part = p;
    return {};
}
#endif

uint8_t* g_mem = nullptr;
thread_local PPCContext* t_ppc = nullptr;
std::atomic<int> g_game_tid{0};                    // (video.h)

// Every virtual call and callback of the game asks: the executable's code gets a table with a place for each of
// its instructions (4 bytes a place: an index into g_ppc_funcs, one up; 0: no function there), made at the first
// question. What lies further off (an RSO module's virtual addresses) is searched for.
namespace {
struct FuncMap {
    uint32_t base = 0, words = 0;
    std::vector<uint32_t> at;
    FuncMap() {
        if (!g_ppc_nfuncs) return;
        constexpr uint32_t MOST = 16u << 20;                 // bytes of code
        base = g_ppc_funcs[0].addr;
        size_t n = 0;
        while (n < g_ppc_nfuncs && g_ppc_funcs[n].addr - base < MOST) ++n;
        words = (g_ppc_funcs[n - 1].addr - base) / 4 + 1;
        at.assign(words, 0);
        for (size_t i = n; i-- > 0;) if (!((g_ppc_funcs[i].addr - base) & 3)) at[(g_ppc_funcs[i].addr - base) / 4] = (uint32_t)i + 1;
    }
};
}  // namespace

PPCFunc ppc_lookup(uint32_t addr) {
    static const FuncMap map;
    const uint32_t w = (addr - map.base) >> 2;
    if (PPC_LIKELY(w < map.words && !((addr - map.base) & 3)))
        if (const uint32_t i = map.at[w]) return g_ppc_funcs[i - 1].fn;
    size_t lo = 0, hi = g_ppc_nfuncs;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (g_ppc_funcs[mid].addr < addr) lo = mid + 1; else hi = mid;
    }
    if (lo < g_ppc_nfuncs && g_ppc_funcs[lo].addr == addr) return g_ppc_funcs[lo].fn;
    // a loaded RSO module's code: recompiled at a virtual address
    if (uint32_t v = rso_virtual(addr)) return ppc_lookup(v);
    return nullptr;
}

// WIIKIT_ICALLS=1: indirect calls (bctrl, blrl: virtual calls, callbacks, a
// script engine's natives) counted by target, the most called reported every
// five seconds with their names. A window on code that runs through tables.
namespace {
struct ICalls {
    std::mutex mx;
    std::unordered_map<uint32_t, uint64_t> n;
    std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now();
};
ICalls* icalls() {
    static ICalls* ic = std::getenv("WIIKIT_ICALLS") ? new ICalls : nullptr;
    return ic;
}
// The generated code leaves registers where they are on the strength of that list: one reached all the same is a fault.
bool untaken(uint32_t addr) {
    static const size_t n = [] { size_t k = 0; while (g_ppc_untaken[k]) ++k; return k; }();
    return std::binary_search(g_ppc_untaken, g_ppc_untaken + n, addr);
}
void count_icall(ICalls& ic, uint32_t addr) {
    std::lock_guard<std::mutex> lk(ic.mx);
    if (!ic.n[addr]++ && untaken(addr)) rt_log("icalls: %s is not a function reached through a pointer, says whole.py", rt_name(addr).c_str());
    auto now = std::chrono::steady_clock::now();
    if (now - ic.last < std::chrono::seconds(5)) return;
    ic.last = now;
    std::vector<std::pair<uint64_t, uint32_t>> top;
    for (auto& [a, k] : ic.n) top.push_back({k, a});
    std::sort(top.rbegin(), top.rend());
    std::fprintf(stderr, "icalls: %zu targets in 5 s\n", top.size());
    for (size_t i = 0; i < top.size() && i < 40; ++i)
        std::fprintf(stderr, "  %10llu  %s\n", (unsigned long long)top[i].first, rt_name(top[i].second).c_str());
    ic.n.clear();
}
}  // namespace

void ppc_call_indirect(PPCContext& c, uint32_t addr) {
    if (ICalls* ic = icalls()) count_icall(*ic, addr);
    PPCFunc f = ppc_lookup(addr);
    if (!f) {
        std::fprintf(stderr, "wiikit: indirect call to %s, not a function\n", rt_name(addr).c_str());
        rt_backtrace(c, stderr);
        std::exit(1);
    }
    f(c);
}

PPCFunc ppc_hook(const char* name, PPCFunc fn) {
    for (const PPCHook* h = g_ppc_hooks; h->name; ++h)
        if (!std::strcmp(h->name, name)) { *h->slot = fn; return h->orig; }
    return nullptr;
}

namespace {
struct Layer { const char* name; void (*install)(); };
std::vector<Layer>& layers() { static std::vector<Layer> v; return v; }   // filled during static init
}

RtGameLayer::RtGameLayer(const char* name, void (*install)()) { layers().push_back({name, install}); }

void rt_game_install() {
    for (const Layer& l : layers()) {
        rt_log("wiiboot: game layer %s", l.name);
        l.install();
    }
}

uint32_t ppc_symbol(const char* name) {
    for (const PPCSymbol* s = g_ppc_symbols; s->name; ++s)
        if (!std::strcmp(s->name, name)) return s->addr;
    return 0;
}

// ---- above 0xC0000000 ---------------------------------------------------------------------
uint32_t (*g_efb_peek)(uint32_t addr) = nullptr;

uint32_t ppc_io_read(uint32_t a, int size) {
    if ((a & 0xFE000000u) == 0xCC000000u) return ppc_mmio_read(a, size);
    if ((a & 0xFF000000u) == 0xC8000000u) {            // the EFB, as the CPU reads it
        uint32_t v = g_efb_peek ? g_efb_peek(a & ~3u) : 0;
        return size == 4 ? v : size == 2 ? v >> (16 - 8 * (a & 2)) & 0xFFFF : v >> (24 - 8 * (a & 3)) & 0xFF;
    }
    uint8_t* p = host(a);
    switch (size) {
    case 1: return *p;
    case 2: { uint16_t v; std::memcpy(&v, p, 2); return PPC_BSWAP16(v); }
    default: { uint32_t v; std::memcpy(&v, p, 4); return PPC_BSWAP32(v); }
    }
}

void ppc_io_write(uint32_t a, uint32_t v, int size) {
    if ((a & 0xFE000000u) == 0xCC000000u) { ppc_mmio_write(a, v, size); return; }
    if ((a & 0xFF000000u) == 0xC8000000u) {            // the EFB written by the CPU (GXPoke*): not kept
        static bool told = false;
        if (!told) { told = true; rt_log("wiikit: the CPU writes the EFB (%08X): ignored", a); }
        return;
    }
    uint8_t* p = host(a);
    switch (size) {
    case 1: *p = (uint8_t)v; break;
    case 2: { uint16_t x = PPC_BSWAP16((uint16_t)v); std::memcpy(p, &x, 2); break; }
    default: { uint32_t x = PPC_BSWAP32(v); std::memcpy(p, &x, 4); break; }
    }
}

// The locked cache's DMA engine (LCLoadData, LCStoreData): writing DMA_L with
// its trigger bit moves (DMA_U length << 2 | DMA_L length) 32-byte lines,
// 0 meaning 128, between memory and the locked cache, in the direction of
// DMA_L's load bit. It completes at once: the trigger reads back clear and
// HID2's queue length stays 0, so LCQueueWait never waits. A store to the
// gather pipe's address feeds the GX FIFO, as NW4R's display-list path does.
uint32_t g_ppc_spr[1024];

uint32_t ppc_lc_dma(uint32_t dma_u, uint32_t dma_l) {
    if (!(dma_l & 2)) return dma_l;
    uint32_t lines = (dma_u & 0x1F) << 2 | (dma_l >> 2 & 3);
    if (!lines) lines = 128;
    uint32_t mem = dma_u & 0xFFFFFFE0u, lc = dma_l & 0xFFFFFFE0u, n = lines * 32;
    uint8_t* cache = host(lc);
    if (dma_l & 0x10) {                                          // memory -> locked cache
        std::memcpy(cache, host(virt(mem & 0x1FFFFFFFu)), n);
    } else if ((mem & 0x0FFFF000u) == 0x0C008000u) {             // locked cache -> the GX FIFO
        for (uint32_t i = 0; i < n; i += 4) {
            uint32_t w;
            std::memcpy(&w, cache + i, 4);
            ppc_mmio_write(0xCC008000u, PPC_BSWAP32(w), 4);
        }
    } else {                                                     // locked cache -> memory
        std::memcpy(host(virt(mem & 0x1FFFFFFFu)), cache, n);
    }
    return dma_l & ~2u;
}

void ppc_lswx(PPCContext& c, int rd, uint32_t ea, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) {
        int r = (rd + i / 4) & 31;
        if (i % 4 == 0) c.r[r] = 0;
        c.r[r] |= (uint32_t)ld8(ea + i) << (24 - 8 * (i % 4));
    }
}
void ppc_stswx(PPCContext& c, int rs, uint32_t ea, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i)
        st8(ea + i, (uint8_t)(c.r[(rs + i / 4) & 31] >> (24 - 8 * (i % 4))));
}

std::string guest_cstr(uint32_t addr, size_t max) {
    std::string s;
    for (size_t i = 0; i < max; ++i) {
        char ch = (char)ld8(addr + (uint32_t)i);
        if (!ch) break;
        s += ch;
    }
    return s;
}

// ---- names -----------------------------------------------------------------------------
static std::map<uint32_t, std::pair<uint32_t, std::string>> g_names;   // addr -> (size, name)

void rt_load_symbols(const char* tsv) {
    std::ifstream f(tsv);
    std::string line;
    std::getline(f, line);                         // header
    while (std::getline(f, line)) {
        std::vector<std::string> col;
        std::stringstream ss(line);
        std::string x;
        while (std::getline(ss, x, '\t')) col.push_back(x);
        if (col.size() < 7 || col[3] != "2") continue;   // functions only
        uint32_t a = (uint32_t)std::stoul(col[0], nullptr, 16), sz = (uint32_t)std::stoul(col[1]);
        if (a && sz) g_names[a] = {sz, col[6].empty() ? col[5] : col[6]};
    }
}

std::string rt_name(uint32_t a) {
    char buf[32];
    auto it = g_names.upper_bound(a);
    if (it != g_names.begin()) {
        --it;
        if (a < it->first + it->second.first) {
            std::string n = it->second.second;
            if (n.size() > 90) n = n.substr(0, 87) + "...";
            if (a == it->first) return n;
            std::snprintf(buf, sizeof buf, "+0x%X", a - it->first);
            return n + buf;
        }
    }
    if (const RsoModule* m = rso_module_at(a)) {       // a module's code, recompiled
        std::string n = m->name;
        n = n.substr(n.find_last_of("\\/") + 1);
        std::snprintf(buf, sizeof buf, "+0x%X", a - m->vbase);
        return n + buf;
    }
    if (uint32_t v = rso_virtual(a)) return rt_name(v) + " (loaded)";
    std::snprintf(buf, sizeof buf, "%08X", a);
    return buf;
}

void (*rt_tap)(const char*, size_t) = nullptr;
namespace {
void tapped(const char* fmt, va_list ap) {
    char b[2048];
    const int n = std::vsnprintf(b, sizeof b, fmt, ap);
    if (n > 0) rt_tap(b, std::min<size_t>((size_t)n, sizeof b - 1));
}
}  // namespace
void rt_log(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fputc('\n', stderr);
    if (rt_tap) { va_start(ap, fmt); tapped(fmt, ap); va_end(ap); }
}
void rt_note(const char* fmt, ...) {
    static const bool tell = std::getenv("WIIKIT_PERF") != nullptr && !std::getenv("WIIKIT_SLOWALT");
    va_list ap;
    if (tell) { va_start(ap, fmt); std::vfprintf(stderr, fmt, ap); va_end(ap); std::fputc('\n', stderr); }
    if (rt_tap) { va_start(ap, fmt); tapped(fmt, ap); va_end(ap); }
}

void rt_backtrace(const PPCContext& c, FILE* out, int max) {
    std::fprintf(out, "  lr  %08X  %s\n", c.lr, rt_name(c.lr).c_str());
    uint32_t sp = c.r[1];
    // Also asked from another thread while this one runs (os_report_running): the stack may be half changed, so only real memory is read.
    const auto real = [](uint32_t a) { return !(a & 3) && ((a >= 0x80000000u && a < 0x817FFFF8u) || (a >= 0x90000000u && a < 0x93FFFFF8u)); };
    for (int i = 0; i < max && real(sp); ++i) {
        uint32_t next = ld32(sp);
        if (next <= sp || !real(next)) break;
        uint32_t lr = ld32(next + 4);
        std::fprintf(out, "  %08X  %s\n", lr, rt_name(lr).c_str());
        sp = next;
    }
}

void (*rt_on_die)(const char*) = nullptr;

[[noreturn]] void rt_die(const char* fmt, ...) {
    va_list ap;
    if (rt_on_die) {                                          // told once: by the first thread, after the log
        static std::atomic<bool> dying{false};
        static thread_local bool mine = false;
        if (dying.exchange(true)) {
            if (mine) std::_Exit(1);
            for (;;) std::this_thread::sleep_for(std::chrono::hours(1));
        }
        mine = true;
    }
    va_start(ap, fmt);
    std::fprintf(stderr, "wiikit: ");
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fputc('\n', stderr);
    if (t_ppc) rt_backtrace(*t_ppc, stderr);
    std::fflush(stderr);
    std::fflush(stdout);
    if (rt_on_die) {
        char what[700];
        va_start(ap, fmt);
        std::vsnprintf(what, sizeof what, fmt, ap);
        va_end(ap);
        rt_on_die(what);
    }
    std::_Exit(1);
}
