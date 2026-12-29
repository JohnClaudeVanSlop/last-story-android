// wiikit runtime — the Gekko/Broadway CPU as seen by recompiled code.
//
// Recompiled functions have the signature `void f_XXXXXXXX(PPCContext& c)`
// and touch guest state only through this header: registers in PPCContext,
// memory through ld*/st* (big-endian guest byte order, a flat 4 GiB host
// reservation at g_mem), and a handful of out-of-line services the runtime
// provides (indirect calls, system calls, traps, MMIO, time base, the
// decrementer, and interrupt delivery at safe points: loop back-edges and
// any mtmsr that sets MSR[EE]).
//
// Semantics follow the 750CL manual; where Gekko differs from a plain
// PowerPC 750 (paired singles, single-precision results filling both
// halves of an FPR) the rules are Dolphin's interpreter's.
#pragma once
#include <atomic>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <limits>

#if defined(_MSC_VER) && !defined(__clang__)
#include <stdlib.h>
#define PPC_BSWAP16 _byteswap_ushort
#define PPC_BSWAP32 _byteswap_ulong
#define PPC_LIKELY(x) (x)
#define PPC_UNLIKELY(x) (x)
#define PPC_NOINLINE __declspec(noinline)
#else
#define PPC_BSWAP16 __builtin_bswap16
#define PPC_BSWAP32 __builtin_bswap32
#define PPC_LIKELY(x) __builtin_expect(!!(x), 1)
#define PPC_UNLIKELY(x) __builtin_expect(!!(x), 0)
#define PPC_NOINLINE __attribute__((noinline))
#define PPC_INLINE inline __attribute__((always_inline))
#endif

struct PPCContext {
    uint32_t r[32];
    double   f[32];     // ps0 (the FPR as a double)
    double   ps1[32];   // paired-single second half
    uint8_t  cr[32];    // one byte per CR bit: 4*field + {0 lt, 1 gt, 2 eq, 3 so}
    uint32_t lr, ctr;
    uint8_t  xer_so, xer_ov, xer_ca, xer_bc;
    uint32_t fpscr, msr;
    uint32_t gqr[8];
    uint32_t sr[16];
    uint32_t spr[1024]; // every other SPR, by number
    uint32_t reserve;   // lwarx reservation address
};

typedef void (*PPCFunc)(PPCContext&);

// The generated tables: address -> function, replaceable functions, named data.
struct PPCFuncEntry { uint32_t addr; PPCFunc fn; };
struct PPCHook { const char* name; uint32_t addr; PPCFunc orig; PPCFunc* slot; };
struct PPCSymbol { const char* name; uint32_t addr; };
struct PPCResume { uint32_t pc; void (*fn)(PPCContext&, uint32_t pc); };   // a function entered after one of its calls (snap.cpp)
// An RSO module recompiled with the executable: its name (the header's) and
// where the recompiler linked it (wiikit/rso.py, runtime/rso.cpp).
struct RsoModule { const char* name; uint32_t vbase; uint32_t size; };

// ---- services provided by the runtime ------------------------------------------------
#ifdef WIIKIT_SPLIT
#pragma GCC visibility push(default)                       // the game's library finds these in the runtime's (part.h)
#endif
extern uint8_t* g_mem;
void     ppc_call_indirect(PPCContext& c, uint32_t addr);   // bctrl, blrl, indirect tail calls
void     ppc_syscall(PPCContext& c, uint32_t addr);
void     ppc_trap(PPCContext& c, uint32_t addr);
void     ppc_unimplemented(PPCContext& c, uint32_t addr, const char* what);
uint32_t ppc_mmio_read(uint32_t addr, int size);
void     ppc_mmio_write(uint32_t addr, uint32_t value, int size);
uint32_t ppc_io_read(uint32_t addr, int size);              // any address >= 0xC0000000
void     ppc_io_write(uint32_t addr, uint32_t value, int size);
void     ppc_pipe_pair(const uint8_t* b);                   // two words to the write-gather pipe (0xCC008xxx), as they lie in memory
uint64_t ppc_timebase();
void     ppc_mttb(int upper, uint32_t v);
void     ppc_mtdec(uint32_t v);
uint32_t ppc_mfdec();
void     ppc_lswx(PPCContext& c, int rd, uint32_t ea, uint32_t n);
void     ppc_stswx(PPCContext& c, int rs, uint32_t ea, uint32_t n);
uint32_t ppc_lc_dma(uint32_t dma_u, uint32_t dma_l);        // mtspr DMA_L: the locked cache's DMA; returns DMA_L
void     ppc_wpar_write(uint32_t wpar);                     // mtspr WPAR: the gather buffer's partial burst dropped
extern uint32_t g_ppc_spr[1024];                            // the processor's own SPRs (HID0/1/2/4, WPAR, DMA)

// Replace a named function (from the hook list the code was generated with);
// returns the recompiled original, or nullptr if the executable lacks it.
PPCFunc  ppc_hook(const char* name, PPCFunc fn);
uint32_t ppc_symbol(const char* name);                      // 0 if not in the list

// ---- interrupts --------------------------------------------------------------------
// Nonzero when an interrupt may be ready. Recompiled code checks it at every
// backward branch and whenever it sets MSR[EE]; the runtime then delivers
// whatever is pending, if MSR[EE] allows, through the guest's own handlers.
extern std::atomic<uint32_t> g_ppc_pending;
void ppc_poll(PPCContext& c);
#define PPC_POLL(c) do { if (PPC_UNLIKELY(g_ppc_pending.load(std::memory_order_relaxed))) ppc_poll(c); } while (0)
// The same in a function that works on a copy of its registers (recomp/locals.py): written back, and read again after.
#define PPC_POLL_LOCAL(out, c, in) do { if (PPC_UNLIKELY(g_ppc_pending.load(std::memory_order_relaxed))) { out; ppc_poll(c); in; } } while (0)
// The back-edge of a loop that can only end by an interrupt (the recompiler
// finds them: the SDK's idle loop): the host thread waits for the line.
void ppc_idle(PPCContext& c);
#ifdef WIIKIT_SPLIT
#pragma GCC visibility pop
#endif
#define PPC_IDLE(c) ppc_idle(c)
static inline void ppc_mtmsr(PPCContext& c, uint32_t v) {
    c.msr = v;
    if (v & 0x8000u) PPC_POLL(c);
}

// ---- memory ---------------------------------------------------------------------
// Below 0xC0000000 the guest address indexes host memory directly (MEM1 at
// 0x80000000, MEM2 at 0x90000000). Above it, ppc_io_*: the uncached mirrors
// (0xC0000000, 0xD0000000), the hardware (0xCC000000-0xCDFFFFFF: GX FIFO
// pipe, PI, VI, DSP, the Hollywood registers...) and the locked cache.
#define PPC_IS_IO(a) ((a) >= 0xC0000000u)

static inline uint8_t ld8(uint32_t a) {
    if (PPC_UNLIKELY(PPC_IS_IO(a))) return (uint8_t)ppc_io_read(a, 1);
    return g_mem[a];
}
static inline uint16_t ld16(uint32_t a) {
    if (PPC_UNLIKELY(PPC_IS_IO(a))) return (uint16_t)ppc_io_read(a, 2);
    uint16_t v; std::memcpy(&v, g_mem + a, 2); return PPC_BSWAP16(v);
}
static inline uint32_t ld32(uint32_t a) {
    if (PPC_UNLIKELY(PPC_IS_IO(a))) return ppc_io_read(a, 4);
    uint32_t v; std::memcpy(&v, g_mem + a, 4); return PPC_BSWAP32(v);
}
static inline uint64_t ld64(uint32_t a) {
    return ((uint64_t)ld32(a) << 32) | ld32(a + 4);
}
static inline void st8(uint32_t a, uint8_t v) {
    if (PPC_UNLIKELY(PPC_IS_IO(a))) { ppc_io_write(a, v, 1); return; }
    g_mem[a] = v;
}
static inline void st16(uint32_t a, uint16_t v) {
    if (PPC_UNLIKELY(PPC_IS_IO(a))) { ppc_io_write(a, v, 2); return; }
    v = PPC_BSWAP16(v); std::memcpy(g_mem + a, &v, 2);
}
static inline void st32(uint32_t a, uint32_t v) {
    if (PPC_UNLIKELY(PPC_IS_IO(a))) { ppc_io_write(a, v, 4); return; }
    v = PPC_BSWAP32(v); std::memcpy(g_mem + a, &v, 4);
}
static inline void st64(uint32_t a, uint64_t v) {
    st32(a, (uint32_t)(v >> 32)); st32(a + 4, (uint32_t)v);
}
static inline void ppc_dcbz(uint32_t ea) {
    ea &= ~31u;
    for (int i = 0; i < 32; i += 4) st32(ea + i, 0);
}

// ---- bit helpers ------------------------------------------------------------------
static inline uint32_t rotl32(uint32_t x, uint32_t n) {
    n &= 31; return n ? (x << n) | (x >> (32 - n)) : x;
}
static inline uint32_t cntlzw(uint32_t x) {
#if defined(_MSC_VER) && !defined(__clang__)
    unsigned long i; return _BitScanReverse(&i, x) ? 31 - i : 32;
#else
    return x ? (uint32_t)__builtin_clz(x) : 32;
#endif
}
static inline double   as_f64(uint64_t u) { double d; std::memcpy(&d, &u, 8); return d; }
static inline uint64_t as_u64(double d)   { uint64_t u; std::memcpy(&u, &d, 8); return u; }
static inline float    as_f32(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }
static inline uint32_t as_u32(float f)    { uint32_t u; std::memcpy(&u, &f, 4); return u; }

// What is given the context is always built into its caller: a function that works on a copy of its registers
// (recomp/locals.py) must never hand the copy's address on, or none of them could stay in the processor.

// ---- condition register -------------------------------------------------------------
static PPC_INLINE void cr_set(PPCContext& c, int field, bool lt, bool gt, bool eq, bool so) {
    uint8_t* b = &c.cr[field * 4];
    b[0] = lt; b[1] = gt; b[2] = eq; b[3] = so;
}
static PPC_INLINE void cr_cmp_s(PPCContext& c, int field, int32_t a, int32_t b) {
    cr_set(c, field, a < b, a > b, a == b, c.xer_so);
}
static PPC_INLINE void cr_cmp_u(PPCContext& c, int field, uint32_t a, uint32_t b) {
    cr_set(c, field, a < b, a > b, a == b, c.xer_so);
}
static PPC_INLINE void cr0_rc(PPCContext& c, uint32_t v) { cr_cmp_s(c, 0, (int32_t)v, 0); }
static PPC_INLINE void cr1_rc(PPCContext& c) {          // FP record form: CR1 = FPSCR[FX FEX VX OX]
    uint32_t f = c.fpscr;
    cr_set(c, 1, f >> 31 & 1, f >> 30 & 1, f >> 29 & 1, f >> 28 & 1);
}
static PPC_INLINE uint32_t mfcr(const PPCContext& c) {
    uint32_t v = 0;
    for (int i = 0; i < 32; ++i) v |= (uint32_t)c.cr[i] << (31 - i);
    return v;
}
static PPC_INLINE void mtcrf(PPCContext& c, uint32_t crm, uint32_t v) {
    for (int fld = 0; fld < 8; ++fld)
        if (crm & (0x80u >> fld))
            for (int k = 0; k < 4; ++k) c.cr[fld * 4 + k] = v >> (31 - (fld * 4 + k)) & 1;
}
static PPC_INLINE uint32_t mfxer(const PPCContext& c) {
    return (uint32_t)c.xer_so << 31 | (uint32_t)c.xer_ov << 30 | (uint32_t)c.xer_ca << 29 | c.xer_bc;
}
static PPC_INLINE void mtxer(PPCContext& c, uint32_t v) {
    c.xer_so = v >> 31 & 1; c.xer_ov = v >> 30 & 1; c.xer_ca = v >> 29 & 1; c.xer_bc = v & 0x7F;
}

// ---- integer arithmetic with carry ------------------------------------------------------
// Carrying forms compute a + b + cin in 64 bits; CA is bit 32.
static PPC_INLINE uint32_t add_ca(PPCContext& c, uint32_t a, uint32_t b, uint32_t cin) {
    uint64_t s = (uint64_t)a + b + cin; c.xer_ca = (uint8_t)(s >> 32); return (uint32_t)s;
}
static PPC_INLINE void set_ov(PPCContext& c, bool ov) { c.xer_ov = ov; if (ov) c.xer_so = 1; }
static inline uint32_t divw(uint32_t a, uint32_t b) {
    int32_t sa = (int32_t)a, sb = (int32_t)b;
    if (sb == 0) return sa < 0 ? 0xFFFFFFFFu : 0;
    if (a == 0x80000000u && sb == -1) return 0xFFFFFFFFu;
    return (uint32_t)(sa / sb);
}
static inline uint32_t divwu(uint32_t a, uint32_t b) { return b ? a / b : 0; }
static inline uint32_t slw(uint32_t a, uint32_t n) { n &= 63; return n > 31 ? 0 : a << n; }
static inline uint32_t srw(uint32_t a, uint32_t n) { n &= 63; return n > 31 ? 0 : a >> n; }
static PPC_INLINE uint32_t sraw(PPCContext& c, uint32_t a, uint32_t n) {
    n &= 63;
    int32_t s = (int32_t)a;
    if (n > 31) { c.xer_ca = s < 0; return s < 0 ? 0xFFFFFFFFu : 0; }
    c.xer_ca = s < 0 && n && (a & ((1u << n) - 1)) != 0;
    return (uint32_t)(s >> n);
}
static inline bool trap_cond(uint32_t to, uint32_t a, uint32_t b) {
    int32_t sa = (int32_t)a, sb = (int32_t)b;
    return ((to & 16) && sa < sb) || ((to & 8) && sa > sb) || ((to & 4) && a == b) ||
           ((to & 2) && a < b) || ((to & 1) && a > b);
}

// ---- floating point -------------------------------------------------------------------
static inline double rs(double x) { return (double)(float)x; }     // round to single
static PPC_INLINE void fp_single(PPCContext& c, int d, double v) {      // single ops fill ps0 and ps1
    double r = rs(v); c.f[d] = r; c.ps1[d] = r;
}
static PPC_INLINE void fcmp(PPCContext& c, int field, double a, double b) {
    bool un = std::isnan(a) || std::isnan(b);
    cr_set(c, field, !un && a < b, !un && a > b, !un && a == b, un);
    c.fpscr = (c.fpscr & ~0xF000u) | ((uint32_t)(un ? 1 : a < b ? 8 : a > b ? 4 : 2) << 12);
}
static PPC_INLINE double fctiw_bits(PPCContext& c, double b, bool truncate) {
    int32_t v;
    if (std::isnan(b)) v = INT32_MIN;
    else if (b >= 2147483648.0) v = INT32_MAX;
    else if (b < -2147483648.0) v = INT32_MIN;
    else if (truncate) v = (int32_t)b;
    else {
        switch (c.fpscr & 3) {                     // RN field
        case 0: v = (int32_t)std::nearbyint(b); break;
        case 1: v = (int32_t)b; break;
        case 2: v = (int32_t)std::ceil(b); break;
        default: v = (int32_t)std::floor(b); break;
        }
    }
    return as_f64(0xFFF8000000000000ull | (uint32_t)v);
}
static inline double fres(double b) { return rs(1.0 / b); }
static inline double frsqrte(double b) { return 1.0 / std::sqrt(b); }
static PPC_INLINE void mtfsf(PPCContext& c, uint32_t fm, double b) {
    uint32_t v = (uint32_t)as_u64(b), m = 0;
    for (int i = 0; i < 8; ++i) if (fm & (0x80u >> i)) m |= 0xF0000000u >> (i * 4);
    c.fpscr = (c.fpscr & ~m) | (v & m);
}

// ---- paired-single quantisation (GQRs) --------------------------------------------------
// 2^e for the GQR's scale range (-32..31), built from its exponent bits: psq_l
// and psq_st are in the inner loops of skinning, too hot for a libm call
static inline double pow2(int e) { return as_f64((uint64_t)(1023 + e) << 52); }
static PPC_INLINE double ps_dequant(uint32_t type, int scale, uint32_t ea, int* size) {
    if (type < 4) { *size = 4; return (double)as_f32(ld32(ea)); }
    const double k = pow2(-scale);
    switch (type) {
    case 4: *size = 1; return ld8(ea) * k;
    case 5: *size = 2; return ld16(ea) * k;
    case 6: *size = 1; return (int8_t)ld8(ea) * k;
    case 7: *size = 2; return (int16_t)ld16(ea) * k;
    default: *size = 4; return (double)as_f32(ld32(ea));
    }
}
static PPC_INLINE void ps_quant(uint32_t type, int scale, uint32_t ea, double v, int* size) {
    if (type < 4) { *size = 4; st32(ea, as_u32((float)v)); return; }
    const double x = v * pow2(scale);
    auto clampi = [](double y, double lo, double hi) { return y != y ? 0 : y < lo ? lo : y > hi ? hi : y; };
    switch (type) {
    case 4: *size = 1; st8(ea, (uint8_t)clampi(x, 0, 255)); break;
    case 5: *size = 2; st16(ea, (uint16_t)clampi(x, 0, 65535)); break;
    case 6: *size = 1; st8(ea, (uint8_t)(int8_t)clampi(x, -128, 127)); break;
    case 7: *size = 2; st16(ea, (uint16_t)(int16_t)clampi(x, -32768, 32767)); break;
    default: *size = 4; st32(ea, as_u32((float)v)); break;
    }
}
static inline int gqr_scale(uint32_t s6) { return (int)(s6 & 0x20 ? s6 | ~0x3Fu : s6); }
struct PsPair { double a, b; };
inline PPC_NOINLINE PsPair psq_load_slow(uint32_t g, uint32_t ea, int w) {       // integers, the hardware's addresses
    uint32_t type = g >> 16 & 7;
    int scale = gqr_scale(g >> 24 & 0x3F), sz;
    PsPair v;
    v.a = ps_dequant(type, scale, ea, &sz);
    v.b = w ? 1.0 : ps_dequant(type, scale, ea + sz, &sz);
    return v;
}
inline PPC_NOINLINE void psq_store_slow(uint32_t g, uint32_t ea, double a, double b, int w) {
    uint32_t type = g & 7;
    int scale = gqr_scale(g >> 8 & 0x3F), sz;
    ps_quant(type, scale, ea, a, &sz);
    if (!w) ps_quant(type, scale, ea + sz, b, &sz);
}
// Both numbers of a register travel in one of the host's (the compiler takes the pair apart only where it must): read,
// swapped, widened, calculated with and rounded together.
typedef double PsV __attribute__((vector_size(16)));
typedef float PsF __attribute__((vector_size(8)));
typedef uint8_t PsB __attribute__((vector_size(8)));
static PPC_INLINE PsB ps_swap(PsB b) { return __builtin_shufflevector(b, b, 3, 2, 1, 0, 7, 6, 5, 4); }
static PPC_INLINE void psq_load(PPCContext& c, int d, uint32_t ea, int w, int i) {
    uint32_t g = c.gqr[i], type = g >> 16 & 7;
    if (PPC_LIKELY(type < 4 && !PPC_IS_IO(ea))) {                   // floats, by far the most; w is a constant: two in one read, or one
        if (w) { uint32_t v; std::memcpy(&v, g_mem + ea, 4); c.f[d] = as_f32(PPC_BSWAP32(v)); c.ps1[d] = 1.0; return; }
        PsB b; std::memcpy(&b, g_mem + ea, 8);
        const PsV v = __builtin_convertvector((PsF)ps_swap(b), PsV);
        c.f[d] = v[0]; c.ps1[d] = v[1];
        return;
    }
    const PsPair v = psq_load_slow(g, ea, w);
    c.f[d] = v.a; c.ps1[d] = v.b;
}
static PPC_INLINE void psq_store(PPCContext& c, int s, uint32_t ea, int w, int i) {
    uint32_t g = c.gqr[i], type = g & 7;
    if (PPC_LIKELY(type < 4)) {
        if (w) {
            const uint32_t v = PPC_BSWAP32(as_u32((float)c.f[s]));
            if (PPC_LIKELY(!PPC_IS_IO(ea))) { std::memcpy(g_mem + ea, &v, 4); return; }
        } else {
            const PsV v = {c.f[s], c.ps1[s]};
            const PsB b = ps_swap((PsB)__builtin_convertvector(v, PsF));
            if (PPC_LIKELY(!PPC_IS_IO(ea))) { std::memcpy(g_mem + ea, &b, 8); return; }
            if ((ea & 0xFFFFF000u) == 0xCC008000u) { ppc_pipe_pair((const uint8_t*)&b); return; }     // a matrix into the GP: six pairs each
        }
    }
    psq_store_slow(g, ea, c.f[s], c.ps1[s], w);
}
// SDK functions written by hand (recomp/known.py puts the call in front of the generated code, which stays for the cases
// left out here). The same sums in the same order, so the same results to the bit, and every register as it is left.
static PPC_INLINE PsV ps_round(PsV v) { return __builtin_convertvector(__builtin_convertvector(v, PsF), PsV); }
static PPC_INLINE PsV ps_get(uint32_t a) { PsB b; std::memcpy(&b, g_mem + a, 8); return __builtin_convertvector((PsF)ps_swap(b), PsV); }
static PPC_INLINE void ps_put(uint32_t a, PsV v) { const PsB b = ps_swap((PsB)__builtin_convertvector(v, PsF)); std::memcpy(g_mem + a, &b, 8); }
static PPC_INLINE PsV ps_both(double d) { return PsV{d, d}; }
// PSMTXConcat(a, b, out), 3 by 4 each; unit: where 0 and 1 lie
static PPC_INLINE bool sdk_mtx_concat(PPCContext& c, uint32_t unit) {
    const uint32_t a = c.r[3], b = c.r[4], o = c.r[5], sp = c.r[1] - 0x40;
    if (PPC_UNLIKELY((c.gqr[0] & 0x00040004u) || a >= 0xBFFFFF00u || b >= 0xBFFFFF00u || o >= 0xBFFFFF00u || c.r[1] >= 0xBFFFFF00u || c.r[1] < 0x40)) return false;
    st32(sp, c.r[1]); st64(sp + 0x08, as_u64(c.f[14])); st64(sp + 0x10, as_u64(c.f[15])); st64(sp + 0x28, as_u64(c.f[31]));
    const PsV b0 = ps_get(b), b1 = ps_get(b + 8), b2 = ps_get(b + 0x10), b3 = ps_get(b + 0x18), b4 = ps_get(b + 0x20), b5 = ps_get(b + 0x28), one = ps_get(unit);
    const PsV m[6] = {ps_get(a), ps_get(a + 8), ps_get(a + 0x10), ps_get(a + 0x18), ps_get(a + 0x20), ps_get(a + 0x28)};
    PsV xy[3], zw[3];
    for (int i = 0; i < 3; ++i) {
        const PsV l = m[2 * i], h = m[2 * i + 1];
        const PsV x = ps_round(b4 * ps_both(h[0]) + ps_round(b2 * ps_both(l[1]) + ps_round(b0 * ps_both(l[0]))));
        const PsV z = ps_round(b5 * ps_both(h[0]) + ps_round(b3 * ps_both(l[1]) + ps_round(b1 * ps_both(l[0]))));
        xy[i] = x; zw[i] = ps_round(one * ps_both(h[1]) + z);
    }
    for (int i = 0; i < 3; ++i) { ps_put(o + 16 * i, xy[i]); ps_put(o + 16 * i + 8, zw[i]); }
    const PsV left[13] = {zw[2], m[1], xy[2], m[3], m[4], m[5], b0, b1, b2, b3, b4, b5, xy[0]};
    for (int i = 0; i < 13; ++i) { c.f[i] = left[i][0]; c.ps1[i] = left[i][1]; }
    c.f[13] = zw[0][0]; c.ps1[13] = zw[0][1]; c.ps1[14] = xy[1][1]; c.ps1[15] = zw[1][1]; c.ps1[31] = one[1]; c.r[6] = unit;
    return true;
}
static PPC_INLINE void ps_set(PPCContext& c, int d, double a, double b) {
    const PsV v = {a, b}, x = __builtin_convertvector(__builtin_convertvector(v, PsF), PsV);
    c.f[d] = x[0]; c.ps1[d] = x[1];
}