// mathtest: the game's own maths routines, called one by one with made-up
// inputs, to compare one processor with another: no hardware, no game running.
//
//     mathtest main.dol list.txt R2 R13 [ADDRESS | calls [PART PARTS]]
//
// For each address of the list (tools/mathlist.py: functions that calculate
// with floats and reach no indirect call), some rounds of inputs that depend
// only on the address and the round. A line for each: how the rounds ended,
// two sums over all registers and all memory written (exact, and with every
// NaN taken as the same), and the exact sum of each round, with an n where a
// NaN (whose sign is the processor's choice) came up in it. With ADDRESS, that one function in full.
// Every page written is put back after each call, so none depends on another.
//
// calls: two builds of the same code compared (tools/calllist.py), functions that call others among them. An indirect
// call, the hardware and a loop's safe point do not end the round: each adds all registers as they are then to the sums
// (the hardware: r1, which an interrupt needs) and gives back made-up ones, now and then in registers a callee keeps too.
// So a register written back too late or read again too seldom changes the sums. PART of PARTS: every so-manyeth function.
#include "mem.h"
#include "ppc.h"
#include "rt.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <map>
#include <string>
#include <vector>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <csignal>
#include <sys/mman.h>
#include <sys/reboot.h>
#include <sys/mount.h>
#include <fcntl.h>
#include <unistd.h>
#endif

// ---- the services (in place of services_stub.cpp): a loop ends after a while ----
struct Stop { char why; };
static int g_polls = 0;
static bool g_calls = false;
std::atomic<uint32_t> g_ppc_pending{1};
static void seen(PPCContext& c, char what, uint32_t addr);
void ppc_poll(PPCContext& c) {
    if (++g_polls > (g_calls ? 3000 : 20000)) throw Stop{'L'};
    if (g_calls && g_polls < 200) seen(c, 'p', 0);
}
void ppc_idle(PPCContext&) { throw Stop{'I'}; }
void ppc_syscall(PPCContext&, uint32_t) { throw Stop{'S'}; }
void ppc_trap(PPCContext&, uint32_t) { throw Stop{'T'}; }
void ppc_unimplemented(PPCContext&, uint32_t, const char*) { throw Stop{'U'}; }
static uint32_t hardware(uint32_t addr, uint32_t v);
uint32_t ppc_mmio_read(uint32_t a, int) { if (!g_calls) throw Stop{'H'}; return hardware(a, 0); }
void ppc_mmio_write(uint32_t a, uint32_t v, int) { if (!g_calls) throw Stop{'H'}; hardware(a, v); }
void ppc_pipe_pair(const uint8_t* b) {
    uint32_t v[2];
    std::memcpy(v, b, 8);
    ppc_io_write(0xCC008000u, PPC_BSWAP32(v[0]), 4);
    ppc_io_write(0xCC008004u, PPC_BSWAP32(v[1]), 4);
}
uint64_t ppc_timebase() { return 0; }
void ppc_mttb(int, uint32_t) {}
void ppc_mtdec(uint32_t) {}
uint32_t ppc_mfdec() { return 0x7FFFFFFFu; }
void ppc_wpar_write(uint32_t) {}

// ---- pages: read-only until written, then kept to be put back; missing ones appear empty ----
constexpr uint32_t PAGE = 4096;
enum : uint8_t { NONE, CLEAN, DIRTY };
static std::vector<uint8_t> g_state(1u << 20, NONE);
static uint32_t g_dirty[8192];
static uint8_t* g_kept;                                  // room for the pages of g_dirty
static int g_ndirty = 0;
static void protect(uint32_t page, bool write) {
#ifdef _WIN32
    DWORD old;
    if (g_state[page] == NONE) VirtualAlloc(g_mem + (size_t)page * PAGE, PAGE, MEM_COMMIT, PAGE_READWRITE);
    VirtualProtect(g_mem + (size_t)page * PAGE, PAGE, write ? PAGE_READWRITE : PAGE_READONLY, &old);
#else
    mprotect(g_mem + (size_t)page * PAGE, PAGE, write ? PROT_READ | PROT_WRITE : PROT_READ);
#endif
}
static uint32_t g_addr = 0;                                    // the function at work
[[noreturn]] static void crashed() {                       // the made-up inputs led it out of the guest's memory: said, and on with the next (isorun.ps1)
    std::printf("%08X crash\n", g_addr);
    std::fflush(stdout);
    std::_Exit(3);
}
static bool fault(uintptr_t a) {
    uintptr_t base = (uintptr_t)g_mem;
    if (a < base || a - base >= (uint64_t(1) << 32)) return false;
    uint32_t page = (uint32_t)((a - base) / PAGE);
    if (g_state[page] == NONE) { protect(page, false); g_state[page] = CLEAN; return true; }
    if (g_state[page] == DIRTY || g_ndirty == 8192) return false;
    std::memcpy(g_kept + (size_t)g_ndirty * PAGE, g_mem + (size_t)page * PAGE, PAGE);
    g_dirty[g_ndirty++] = page;
    protect(page, true);
    g_state[page] = DIRTY;
    return true;
}
#ifdef _WIN32
static LONG WINAPI on_fault(EXCEPTION_POINTERS* ep) {
    const EXCEPTION_RECORD* r = ep->ExceptionRecord;
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2 &&
        fault((uintptr_t)r->ExceptionInformation[1])) return EXCEPTION_CONTINUE_EXECUTION;
    if (g_calls && (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION || r->ExceptionCode == EXCEPTION_STACK_OVERFLOW)) crashed();
    return EXCEPTION_CONTINUE_SEARCH;
}
#else
static void on_fault(int, siginfo_t* si, void*) {
    if (!fault((uintptr_t)si->si_addr)) { if (g_calls) crashed(); std::printf("CRASH at %p\n", si->si_addr); std::fflush(stdout); _exit(3); }
}
#endif
static void put_back() {
    for (int i = 0; i < g_ndirty; ++i) {
        std::memcpy(g_mem + (size_t)g_dirty[i] * PAGE, g_kept + (size_t)i * PAGE, PAGE);
        protect(g_dirty[i], false);
        g_state[g_dirty[i]] = CLEAN;
    }
    g_ndirty = 0;
}

// ---- inputs ----
struct Rng {
    uint64_t s;
    uint64_t next() {
        uint64_t z = (s += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
};
// odd: how strange the numbers may be (0 plain, 1 wide, 2 with NaN, infinities and denormals)
static uint32_t any_float(Rng& g, int odd) {
    uint64_t r = g.next();
    uint32_t sign = (uint32_t)(r >> 63) << 31, man = (uint32_t)r & 0x7FFFFF;
    uint32_t pick = (uint32_t)(r >> 32) & 31;
    if (pick == 0) return sign;                                   // 0, -0
    if (pick == 1) return sign | 0x3F800000u;                     // 1, -1
    if (odd == 2 && pick == 2) return sign | 0x7FC00000u;         // NaN
    if (odd == 2 && pick == 3) return sign | 0x7F800000u;         // infinity
    if (odd == 2 && pick == 4) return sign | man;                 // a denormal
    uint32_t e = odd == 0 ? 120 + (uint32_t)(r >> 40) % 14 : 1 + (uint32_t)(r >> 40) % 253;
    return sign | e << 23 | man;
}

struct Sum {
    uint64_t h = 0x9E3779B97F4A7C15ull;
    void add(uint64_t v) { h = (h ^ v) * 0xFF51AFD7ED558CCDull; h ^= h >> 29; }
};
static Sum* g_sums[3];                                 // exact, one, canon
static uint64_t canon64(uint64_t u) { return (u & 0x7FFFFFFFFFFFFFFFull) > 0x7FF0000000000000ull ? 0x7FF8000000000000ull : u; }
static uint32_t canon32(uint32_t u) { return (u & 0x7FFFFFFFu) > 0x7F800000u ? 0x7FC00000u : u; }

static int g_seen = 0;
static bool g_all = false;                                // every second round: all registers made up, the callee's to keep too
static uint64_t g_seed = 0;
constexpr uint32_t WORK = 0x90100000u, STACK = 0x90300000u;    // eight areas of 64 KB, and a stack
static bool g_nan = false;
static void sum_regs(const PPCContext& c) {
    for (int i = 0; i < 32; ++i) {
        g_sums[0]->add(c.r[i]); g_sums[1]->add(c.r[i]); g_sums[2]->add(canon32(c.r[i]));
        for (double v : {c.f[i], c.ps1[i]}) {
            g_sums[0]->add(as_u64(v)); g_sums[1]->add(as_u64(v)); g_sums[2]->add(canon64(as_u64(v)));
            g_nan |= v != v;
        }
    }
    uint32_t rest[] = {mfcr(c), mfxer(c), c.lr, c.ctr, c.fpscr, c.msr, c.gqr[0], c.gqr[1], c.gqr[2], c.gqr[3], c.gqr[4], c.gqr[5], c.gqr[6], c.gqr[7]};
    for (uint32_t v : rest) for (Sum* s : g_sums) s->add(v);
}
// WHOLE=whole.txt (wiikit.recomp writes it): what each function reads, may write, surely writes and leaves to be read, a
// bit a register. Then only what somebody may still read is compared: at a call what the function called reads, at the end
// what may be read after it; and a call changes only what it may.
struct Regs {
    uint32_t w[5] = {};
    bool has(int i) const { return w[i / 32] >> (i % 32) & 1; }
};
struct Whole { Regs reads, may, must, after; };
static std::unordered_map<uint32_t, Whole> g_whole;
static Whole g_any;
constexpr int REGS = 32 * 4 + 8 + 7;
static uint64_t reg(const PPCContext& c, int i) {
    if (i < 32) return c.r[i];
    if (i < 64) return as_u64(c.f[i - 32]);
    if (i < 96) return as_u64(c.ps1[i - 64]);
    if (i < 128) return c.cr[i - 96];
    if (i < 136) return c.gqr[i - 128];
    switch (i) { case 136: return c.lr; case 137: return c.ctr; case 138: return c.xer_so; case 139: return c.xer_ov; case 140: return c.xer_ca; case 141: return c.xer_bc; }
    return c.fpscr;
}
static void put_reg(PPCContext& c, int i, const PPCContext& from) {
    if (i < 32) c.r[i] = from.r[i];
    else if (i < 64) c.f[i - 32] = from.f[i - 32];
    else if (i < 96) c.ps1[i - 64] = from.ps1[i - 64];
    else if (i < 128) c.cr[i - 96] = from.cr[i - 96];
    else if (i < 136) c.gqr[i - 128] = from.gqr[i - 128];
    else switch (i) { case 136: c.lr = from.lr; break; case 137: c.ctr = from.ctr; break; case 138: c.xer_so = from.xer_so; break; case 139: c.xer_ov = from.xer_ov; break;
                      case 140: c.xer_ca = from.xer_ca; break; case 141: c.xer_bc = from.xer_bc; break; default: c.fpscr = from.fpscr; }
}
static void sum_some(const PPCContext& c, const Regs& which) {
    for (int i = 0; i < REGS; ++i) {
        if (!which.has(i)) continue;
        const uint64_t v = reg(c, i);
        const bool num = i >= 32 && i < 96;
        g_sums[0]->add(v); g_sums[1]->add(v); g_sums[2]->add(num ? canon64(v) : i < 32 ? canon32((uint32_t)v) : v);
        g_nan |= num && as_f64(v) != as_f64(v);
    }
}
static void read_whole(const char* path) {
    FILE* f = std::fopen(path, "r");
    if (!f) { std::printf("no %s\n", path); std::exit(1); }
    char name[16], v[4][64];
    while (std::fscanf(f, "%15s %63s %63s %63s %63s", name, v[0], v[1], v[2], v[3]) == 5) {
        Whole w;
        Regs* to[4] = {&w.reads, &w.may, &w.must, &w.after};
        for (int k = 0; k < 4; ++k)
            for (int n = (int)std::strlen(v[k]), i = 0; i < n; ++i) {
                const char d = v[k][n - 1 - i];
                to[k]->w[i / 8] |= (uint32_t)(d <= '9' ? d - '0' : d - 'A' + 10) << (i % 8 * 4);
            }
        if (!std::strcmp(name, "any")) g_any = w; else g_whole[(uint32_t)std::strtoul(name, nullptr, 16)] = w;
    }
    std::fclose(f);
}
// POISON=n with WHOLE: what the lists say nobody reads gets values that depend on n (before the function what it does not
// read, after a call what nobody reads after it). The sums must be the same for every n, or the lists are wrong. And what a
// function changes without its being in "may" makes its end a !.
static const uint64_t g_poison = std::getenv("POISON") ? std::strtoull(std::getenv("POISON"), nullptr, 10) : 0;
static bool g_fixed(int i) { return i == 1 || i == 2 || i == 13 || (i >= 128 && i < 137) || i == 142; }   // the stack, the data's bases, GQRs, LR, FPSCR
static void poison(PPCContext& c, const Regs& keep, const Regs* only) {
    Rng g{g_poison * 0x9E3779B97F4A7C15ull ^ (uint64_t)g_seen * 0x2545Full ^ g_seed};
    for (int i = 0; i < REGS; ++i) {
        const uint64_t v = g.next();
        if (g_fixed(i) || keep.has(i) || (only && !only->has(i))) continue;
        if (i < 32) c.r[i] = WORK + (uint32_t)(v >> 40) % 8 * 0x10000 + ((uint32_t)v & 0xF0);
        else if (i < 64) c.f[i - 32] = as_f32(any_float(g, 0));
        else if (i < 96) c.ps1[i - 64] = as_f32(any_float(g, 0));
        else if (i < 128) c.cr[i - 96] = v >> 63;
        else if (i == 137) c.ctr = (uint32_t)v & 0xFF;
        else if (i == 138) c.xer_so = v >> 63;
        else if (i == 139) c.xer_ov = v >> 63;
        else if (i == 140) c.xer_ca = v >> 63;
        else c.xer_bc = (uint32_t)v & 15;
    }
}
static const Whole& whole(uint32_t addr) { auto it = g_whole.find(addr); return it == g_whole.end() ? g_any : it->second; }

static void change(PPCContext& c, char what);
static void seen(PPCContext& c, char what, uint32_t addr) {
    for (Sum* s : g_sums) s->add((uint64_t)what << 32 | addr);
    if (g_whole.empty()) sum_regs(c);
    else if (what == 'c') sum_some(c, whole(addr).reads);
    if (++g_seen > 600) throw Stop{'C'};
    if (g_whole.empty() || what != 'c') { change(c, what); return; }
    PPCContext d = c;
    change(d, what);
    const Whole& w = whole(addr);
    Rng g{g_seed ^ (uint64_t)g_seen * 0x7A31ull};
    for (int i = 0; i < REGS; ++i) {
        const uint64_t v = g.next();
        if (i == 1 || i == 2 || i == 13 || (i >= 128 && i < 137) || !w.may.has(i)) continue;
        if (w.must.has(i) && !w.reads.has(i)) {     // it surely sets it, whatever lay there: that may differ, nobody reads it
            if (i < 32) d.r[i] = (uint32_t)v & 15;
            else if (i < 64) d.f[i - 32] = as_f32(any_float(g, 0));
            else if (i < 96) d.ps1[i - 64] = as_f32(any_float(g, 0));
            else if (i < 128) d.cr[i - 96] = v >> 63;
            else if (i == 137) d.ctr = (uint32_t)v & 0xFF;
            else if (i == 138) d.xer_so = v >> 63;
            else if (i == 139) d.xer_ov = v >> 63;
            else if (i == 140) d.xer_ca = v >> 63;
            else if (i == 141) d.xer_bc = (uint32_t)v & 15;
        } else if (!w.must.has(i) && v % 3 == 0) continue;                     // it may, and this time it does not
        put_reg(c, i, d);
    }
    if (g_poison) poison(c, w.after, &w.may);
}
static void change(PPCContext& c, char what) {
    Rng g{g_seed ^ (uint64_t)g_seen * 0x9E37ull};
    auto word = [&]() -> uint32_t { uint64_t v = g.next(); return (v >> 60) < 5 ? (uint32_t)v & 15 : WORK + (uint32_t)(v >> 40) % 8 * 0x10000 + ((uint32_t)v & 0xF0); };
    auto num = [&](int i) { c.f[i] = as_f32(any_float(g, 0)); c.ps1[i] = as_f32(any_float(g, 0)); };
    if (what == 'p' && g_poison) return;
    if (what == 'p') {                                     // an interrupt changes nothing: here one register, to see that it is read again
        if (g_all && g_seen % 3 == 0) {
            for (int i = 3; i < 32; ++i) if (i != 13) { c.r[i] = word(); num(i); }
            for (int i = 0; i < 32; ++i) c.cr[i] = g.next() >> 63;
            c.ctr = word() & 0xFF;
            return;
        }
        const int i = (int)(g.next() % 29) + 3;
        if (g_seen % 5 == 0 && i != 13) c.r[i] = word();
        if (g_seen % 5 == 1) num((int)(g.next() % 32));
        return;
    }
    c.r[0] = word();
    for (int i = 3; i < 13; ++i) c.r[i] = word();
    for (int i = 0; i < 14; ++i) num(i);
    for (int i : {0, 1, 2, 3, 4, 5, 6, 7, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31}) c.cr[i] = g.next() >> 63;
    c.ctr = word();
    c.xer_ca = g.next() >> 63;
    if (g_all) {
        for (int i = 14; i < 32; ++i) { c.r[i] = word(); num(i); }
        for (int i = 8; i < 20; ++i) c.cr[i] = g.next() >> 63;
    } else if (g_seen % 3 == 0) { c.r[14 + g.next() % 18] = word(); num(14 + (int)(g.next() % 18)); c.cr[8 + g.next() % 12] ^= 1; }
}
static uint32_t hardware(uint32_t addr, uint32_t v) {
    for (Sum* s : g_sums) { s->add((uint64_t)addr << 32 | v); s->add(t_ppc->r[1]); }
    if (++g_seen > 600) throw Stop{'H'};
    return (uint32_t)Rng{g_seed ^ (uint64_t)g_seen * 0x51EDull}.next();
}
// Every call of ppc_call_indirect in the generated code comes here (link option --wrap; core.cpp's own stays as it is).
void test_call_indirect(PPCContext& c, uint32_t addr) __asm__("__wrap__Z17ppc_call_indirectR10PPCContextj");
void test_call_indirect(PPCContext& c, uint32_t addr) {
    if (g_calls) { seen(c, 'c', addr); return; }
    PPCFunc f = ppc_lookup(addr);
    if (!f) throw Stop{'C'};
    f(c);
}

int main(int argc, char** argv) {
#ifndef _WIN32
    if (getpid() == 1) {                                          // the only program of a small Linux: the console is ours
        mount("devtmpfs", "/dev", "devtmpfs", 0, nullptr);
        int fd = open("/dev/console", O_RDWR);
        if (fd >= 0) { dup2(fd, 0); dup2(fd, 1); dup2(fd, 2); }
    }
#endif
    if (argc < 5) { std::fprintf(stderr, "usage: mathtest main.dol list.txt R2 R13 [ADDRESS]\n"); return 2; }
    const uint32_t r2 = (uint32_t)std::strtoul(argv[3], nullptr, 16), r13 = (uint32_t)std::strtoul(argv[4], nullptr, 16);
    g_calls = argc > 5 && !std::strcmp(argv[5], "calls");
    const uint32_t only = argc > 5 && !g_calls ? (uint32_t)std::strtoul(argv[5], nullptr, 16) : 0;
    const size_t part = argc > 7 ? std::strtoul(argv[6], nullptr, 10) : 0, parts = argc > 7 ? std::strtoul(argv[7], nullptr, 10) : 1;
    if (const char* w = std::getenv("WHOLE")) read_whole(w);
    if (!mem_init() || !mem_load_dol(argv[1])) { std::printf("no memory, or no %s\n", argv[1]); return 1; }
    std::vector<uint32_t> list;
    if (FILE* f = std::fopen(argv[2], "r")) {
        unsigned a;
        while (std::fscanf(f, "%x", &a) == 1) list.push_back(a);
        std::fclose(f);
    }
    if (only) list = {only};
    if (parts > 1) { std::vector<uint32_t> own; for (size_t i = part; i < list.size(); i += parts) own.push_back(list[i]); list = own; }
    g_kept = static_cast<uint8_t*>(std::malloc(size_t(8192) * PAGE));
    std::memset(g_kept, 0, size_t(8192) * PAGE);
#ifdef _WIN32
    AddVectoredExceptionHandler(1, on_fault);
#else
    struct sigaction sa = {};
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigaction(SIGSEGV, &sa, nullptr);
    sigaction(SIGBUS, &sa, nullptr);
#endif
    for (auto [base, size] : {std::pair<uint32_t, uint32_t>{0x80000000u, 0x01800000u}, {0x90000000u, 0x04000000u}, {0xE0000000u, 0x4000u}})
        for (uint32_t p = base / PAGE; p < (base + size) / PAGE; ++p) { g_state[p] = CLEAN; protect(p, false); }

    constexpr int ROUNDS = 12;
    std::printf("mathtest: %zu functions, %d rounds\n", list.size(), ROUNDS);
    for (uint32_t addr : list) {
        g_addr = addr;
        PPCFunc fn = ppc_lookup(addr);
        if (!fn) { std::printf("%08X missing\n", addr); continue; }
        Sum exact, canon;
        std::string ends, each;
        for (int round = 0; round < ROUNDS; ++round) {
            Rng g{(uint64_t)addr << 8 | (uint32_t)round};
            static PPCContext c;
            c = PPCContext{};
            t_ppc = &c;
            Sum one;
            bool nan = false;
            const int odd = round < 6 ? 0 : round < 9 ? 1 : 2;
            for (uint32_t area = 0; area < 8; ++area)
                for (uint32_t i = 0; i < 0x400; i += 4) st32(WORK + area * 0x10000 + i, any_float(g, odd));
            for (int i = 0; i < 32; ++i) {
                double v = (double)as_f32(any_float(g, odd));
                c.f[i] = v;
                c.ps1[i] = v;
            }
            for (int i = 3; i < 13; ++i) {
                uint64_t v = g.next();
                // pointers; in every third round some are small counts instead
                bool count = round % 3 == 2 && (v >> 60) < 6;
                c.r[i] = count ? (uint32_t)v & 15 : WORK + (uint32_t)(i - 3) % 8 * 0x10000;
            }
            for (int i = 14; i < 32; ++i) c.r[i] = WORK + (uint32_t)i % 8 * 0x10000;
            c.r[1] = STACK;
            c.r[2] = r2;
            c.r[13] = r13;
            c.lr = 0x80000000u;
            c.gqr[2] = 0x00040004; c.gqr[3] = 0x00050005; c.gqr[4] = 0x00060006; c.gqr[5] = 0x00070007;
            g_polls = g_seen = 0;
            g_seed = g.next();
            g_nan = false;
            g_all = round & 1;
            g_sums[0] = &exact; g_sums[1] = &one; g_sums[2] = &canon;
            char end = '.';
            if (g_poison) poison(c, whole(addr).reads, nullptr);
            static PPCContext before;
            before = c;
            try { fn(c); } catch (Stop& s) { end = s.why; }
            if (g_poison && end == '.')
                for (int i = 0; i < REGS; ++i)
                    if (i != 136 && reg(c, i) != reg(before, i) && !whole(addr).may.has(i)) { end = '!'; if (only) std::printf("changed: %d\n", i); }
            ends += end;
            auto both = [&](uint64_t v) { exact.add(v); one.add(v); canon.add(v); };
            both((uint8_t)end);
            // (stopped at the hardware: a function on a copy of its registers has not written them back yet)
            for (int i = 0; i < 32 && end != 'H' && g_whole.empty(); ++i) {
                exact.add(c.r[i]); one.add(c.r[i]); canon.add(canon32(c.r[i]));          // half a NaN on its way through a register
                for (double v : {c.f[i], c.ps1[i]}) {
                    exact.add(as_u64(v)); one.add(as_u64(v)); canon.add(canon64(as_u64(v)));
                    nan |= v != v;
                }
                both(c.cr[i]);
            }
            if (end != 'H' && g_whole.empty()) { both(c.xer_ca); both(c.fpscr); }
            if (g_calls && end != 'H' && g_whole.empty()) sum_regs(c);
            if (end == '.' && !g_whole.empty()) {
                Regs a = whole(addr).after;
                if (g_poison) for (int k = 0; k < 5; ++k) a.w[k] &= whole(addr).must.w[k];     // (the others may just have come through)
                sum_some(c, a);
            }
            nan |= g_nan;
            // (the order the pages were first written in is part of the sum)
            for (int d = 0; d < g_ndirty; ++d) {
                both(g_dirty[d]);
                for (uint32_t i = 0; i < PAGE; i += 4) {
                    uint32_t w;
                    std::memcpy(&w, g_mem + (size_t)g_dirty[d] * PAGE + i, 4);
                    w = PPC_BSWAP32(w);
                    exact.add(w); one.add(w);
                    nan |= canon32(w) == 0x7FC00000u;
                    canon.add(canon32(w));
                }
            }
            if (only) {
                std::printf("round %d ends %c, %d pages written\n", round, end, g_ndirty);
                for (int i = 0; i < 32; ++i)
                    std::printf("  r%-2d %08X  f%-2d %016llX %016llX %g %g\n", i, c.r[i], i, (unsigned long long)as_u64(c.f[i]),
                                (unsigned long long)as_u64(c.ps1[i]), c.f[i], c.ps1[i]);
                for (int d = 0; d < g_ndirty; ++d)
                    for (uint32_t i = 0; i < PAGE; i += 4)
                        if (std::memcmp(g_mem + (size_t)g_dirty[d] * PAGE + i, g_kept + (size_t)d * PAGE + i, 4))
                            std::printf("  [%08X] %08X\n", g_dirty[d] * PAGE + i, ld32(g_dirty[d] * PAGE + i));
            }
            put_back();
            char buf[16];
            std::snprintf(buf, sizeof buf, " %08X%s", (uint32_t)(one.h >> 32), nan ? "n" : "");
            each += buf;
        }
        std::printf("%08X %s %016llX %016llX%s\n", addr, ends.c_str(), (unsigned long long)exact.h, (unsigned long long)canon.h, each.c_str());
    }
    std::printf("mathtest: done\n");
    std::fflush(stdout);
#ifndef _WIN32
    if (getpid() == 1) { sync(); reboot(RB_POWER_OFF); }
#endif
    return 0;
}
