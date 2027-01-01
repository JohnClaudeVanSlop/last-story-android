// TRUE 60, an experiment (TRUE60.md). Forced in before the changed copy of the game's code (build/recomp60).
// 60 steps a second: g_len 0.5 and g_tick on at every second step. Off, or in a cutscene: 1 and always on, and every
// one of these gives the very number the game had.
#pragma once
#include "ppc.h"
extern double g_t60_len, g_t60_sum;                      // the step's length, in the game's own steps (sum: for the fixed parts)
extern uint32_t g_t60_tick;                              // all ones: whole steps count now
extern bool g_t60_half;                                  // the shares and factors are for half a step
// TLS_60FIX (tls.cpp) turns the causes on one by one: 1 whole counters, 2 fixed parts, 4 shares and factors.
static PPC_INLINE double t60_len(double v) { return (double)(float)(v * g_t60_len); }
static PPC_INLINE double t60_part(double v) { return (double)(float)(v * g_t60_sum); }
static PPC_INLINE double t60_whole(double v) { return g_t60_tick ? v : 0; }
static PPC_INLINE double t60_nth(double n) { return !g_t60_half ? n : g_t60_tick ? 2 * n : 2 * n + 1; }
static PPC_INLINE uint32_t t60_count(uint32_t n) { return n & g_t60_tick; }
static PPC_INLINE uint32_t t60_cpart(uint32_t n) { return (uint32_t)(int32_t)((int32_t)n * g_t60_sum); }
static PPC_INLINE double t60_mid(double v) { return g_t60_tick ? v : (double)(float)(v + 0.5); }
static inline double t60_share(double k) { return !g_t60_half || !(k > 0 && k < 1) ? k : (double)(float)(1 - std::sqrt(1 - k)); }
static inline double t60_keep(double k) { return !g_t60_half || !(k > 0) ? k : (double)(float)std::sqrt(k); }
static inline double t60_rel(double v, double k) { return !g_t60_half ? v : (double)(float)(v * (1 - std::sqrt(1 - k)) / k); }
static inline void t60_vec(uint32_t a) { if (g_t60_len != 1) for (int i = 0; i < 12; i += 4) st32(a + i, as_u32((float)(as_f32(ld32(a + i)) * g_t60_len))); }
struct t60_vadd {                                // out = place + speed: only the step's part of the way between the place before and the sum
    const uint32_t out; float p[3]; const bool on = g_t60_len != 1;
    t60_vadd(uint32_t o, uint32_t place) : out(o) { if (on) for (int i = 0; i < 3; i++) p[i] = as_f32(ld32(place + 4 * i)); }
    ~t60_vadd() { if (on) for (int i = 0; i < 3; i++) st32(out + 4 * i, as_u32((float)(p[i] + ((double)as_f32(ld32(out + 4 * i)) - p[i]) * g_t60_len))); }
};
static PPC_INLINE uint32_t t60_rate(uint32_t v) { return g_t60_half ? 30u : v; }
static PPC_INLINE double t60_x(double v, double k) { return !g_t60_half ? v : (double)(float)(v * k); }
static PPC_INLINE void t60_event(PPCContext& c, int field) { if (!g_t60_tick) c.cr[field * 4 + 2] = 0; }
static PPC_INLINE void t60_past(PPCContext& c, int field, int less) { if (!g_t60_tick) { c.cr[field * 4] = less; c.cr[field * 4 + 1] = !less; c.cr[field * 4 + 2] = 0; } }
template <int = 0> uint32_t& t60_kept(uint32_t at) { static uint32_t v[64]; return v[at >> 2 & 63]; }
static inline uint32_t t60_hold(uint32_t at, uint32_t r) { uint32_t& k = t60_kept(at); if (g_t60_tick) k = r; return k; }
void t60_mark(uint32_t at);                               // the main loop's calls, timed (TLS_COST, tls.cpp)
void t60_draw();                                           // a model is drawn
// The effects' library keeps "the length of this step" at -0x7ae0(r13) and "a whole step has passed" at -0x7adc(r13), set by atnEff_Advance only.
// Its side door (0x802328EC: effects moved on by themselves, in the menus) takes what was left there, for good while the game is paused.
// (g, not the function's own copy c: that holds only the registers the function uses.) Forced before a call: whole = the effect is run ahead by whole steps; else this step's own length. Put back afterwards. At 30: nothing.
struct t60_eff {
    PPCContext& c; const bool on = g_t60_len != 1; double len = g_t60_len; uint32_t a = 0, b = 0;
    t60_eff(PPCContext& c_, bool whole) : c(c_) {
        if (!on) return;
        a = ld32(c.r[13] - 0x7ae0); b = ld32(c.r[13] - 0x7adc);
        st32(c.r[13] - 0x7ae0, whole ? 0x3F800000u : 0x3F000000u); st32(c.r[13] - 0x7adc, whole || g_t60_tick ? 1u : 0u);
        if (whole) g_t60_len = 1;
    }
    ~t60_eff() { if (on) { g_t60_len = len; st32(c.r[13] - 0x7ae0, a); st32(c.r[13] - 0x7adc, b); } }
};
