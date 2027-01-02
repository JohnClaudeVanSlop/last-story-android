// The Last Story — the port's own layer over the wiikit runtime.
//
// Linked into wiiboot by tls.cmake; the functions it replaces are listed in
// tls-hooks.txt, which the recompiler takes with --hooks. What belongs here
// is what only this game needs.
#include "slow.h"
#include "rt.h"
#include "video.h"
#include "snap.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <iterator>
#include <set>
#include <string>
#include <thread>
#include <vector>

#ifdef TLS_WATCHING
void wt_frame(uint32_t step);                          // the true 60 search's build (true60/watch.cpp)
#endif
#ifdef TLS_TRUE60
#ifdef WIIKIT_SPLIT                                    // the game's own library finds these in this one (runtime/part.h)
#define T60_OUT __attribute__((visibility("default")))
#else
#define T60_OUT
#endif
T60_OUT double g_t60_len = 1;                          // the 60-step experiment's build (true60/t60.h)
T60_OUT uint32_t g_t60_tick = ~0u;
T60_OUT bool g_t60_half = false;
void (*g_t60_seen)(uint32_t) = nullptr, (*g_t60_random)() = nullptr, (*g_t60_probe)(PPCContext&) = nullptr; uint32_t (*g_t60_steps)() = nullptr;      // tests only: true60/probe.cpp
T60_OUT double g_t60_sum = 1;
#endif

namespace {

uint32_t g_step = 0;                                   // the game's steps since the start or since a quick save was loaded

// The engine's frame ring (atn_graphics_device.cpp): 5 x {FIFO wptr, 0, XFB,
// token}, +0x50 the last written (5: empty), +0x52 the next to leave.
constexpr uint32_t kRing = 0x807C6F68, kRingQueue = 0x807C6F60;
constexpr uint32_t kOSDisableInterrupts = 0x805F1E80, kOSRestoreInterrupts = 0x805F1EC0, kOSSleepThread = 0x805F5C70,
                   kOSWakeupThread = 0x805F5D60;
uint32_t ring_count() {
    uint32_t w = ld16(kRing + 0x50), r = ld16(kRing + 0x52);
    return w == 5 ? 0 : (w >= r ? w - r : w + 5 - r) + 1;
}

// TLS_GFXTRACE=1: the ring traced.
PPCFunc o_swap, o_bp, o_pre, o_post;
bool gfxtrace = std::getenv("TLS_GFXTRACE") != nullptr;
uint32_t traced = 0;
void ring(const char* what, PPCContext& c) {
    if (!gfxtrace || traced > 20000) return;
    traced++;
    uint32_t gd = ld32(c.r[13] - 0x67E0);
    rt_log("gfx: %-5s r3 %08X  ring w %u r %u  flags bp %u flip %u act %u  tok %u  xfb 78 %08X 7c %08X",
           what, c.r[3], ld16(kRing + 0x50), ld16(kRing + 0x52), ld8(c.r[13] - 0x67E7), ld8(c.r[13] - 0x67E6),
           ld8(c.r[13] - 0x67E8), ld16(c.r[13] - 0x67E4), gd ? ld32(gd + 0x78) : 0, gd ? ld32(gd + 0x7C) : 0);
}

// TLS_HITCH=1: frames that take more than 60 ms, and where the guest
// threads are once one is 50 ms old.
bool hitch_on = std::getenv("TLS_HITCH") != nullptr;
std::atomic<int64_t> swap_at{0};
std::atomic<uint32_t> swaps{0};
int64_t now_us() {
    return std::chrono::duration_cast<std::chrono::microseconds>(GameClock::now().time_since_epoch()).count();
}
void hitch_watch() {
    uint32_t seen = 0;
    int64_t told = 0;                                  // the frame's age when last told
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        uint32_t n = swaps.load();
        if (n != seen) { seen = n; told = 0; continue; }
        int64_t age = now_us() - swap_at.load();
        // at 50 ms, and every 2 s after while the game stays stuck
        if (!n || age < 50000 || (told && age - told < 2000000)) continue;
        told = age;
        rt_log("hitch: frame %u late (%.3f s)", n, os_tb_now() / 60750000.0);
        os_report_running(14);
    }
}

// The frame's end. The engine queues the frame and goes on while at most
// one is queued: the CPU a frame ahead, the GP held at the queued frame's
// end (its breakpoint) until the picture before it has been on screen.
// wiikit's GP keeps up with the CPU, so it waits at that breakpoint through
// most of the next frame, and so does everything the CPU asks of it then: a
// character's equipment textures are composed by the GP mid-frame, each
// with a GXDrawDone, which waited for the flip, up to 33 ms; a character
// came in with a stall of 80-130 ms, sound included. The CPU goes on here
// once the ring is empty: its next frame's commands meet no breakpoint.
// (TLS_AHEAD=1: the engine's own rule, a frame ahead.)
bool ahead = std::getenv("TLS_AHEAD") != nullptr;

// TLS_PEEK=1: read only. The object at -0x6718(r13), whose fields the 60 fps
// cheat and others patch at fixed addresses, and the cheat's cutscene flag
// (8087FE78) whenever it changes.
bool peek_on = std::getenv("TLS_PEEK") != nullptr;
void peek(PPCContext& c) {
    static uint32_t n = 0, flag = 0xFFFFFFFF, obj = 0xFFFFFFFF;
    ++n;
    uint32_t f = ld32(0x8087FE78), o = ld32(c.r[13] - 0x6718);
    if (f != flag) rt_log("peek: frame %u, %.2f s: 8087FE78 %08X -> %08X", n, os_tb_now() / 60750000.0, flag, f);
    flag = f;
    if (o == obj && n % 900) return;
    obj = o;
    if (o < 0x80000000u || o >= 0x94000000u) { rt_log("peek: frame %u: -0x6718(r13) = %08X", n, o); return; }
    auto fl = [&](uint32_t off) { uint32_t u = ld32(o + off); float v; std::memcpy(&v, &u, 4); return (double)v; };
    rt_log("peek: frame %u: -0x6718(r13) = %08X; +3A4 speed %g; +550 %08X; +410 %08X; +324 %08X; +FC %g +100 %g", n, o,
           fl(0x3A4), ld32(o + 0x550), ld32(o + 0x410), ld32(o + 0x324), fl(0xFC), fl(0x100));
}
void frame_mode(PPCContext& c);
bool in_event(PPCContext& c);
uint32_t game_task(PPCContext& c);
bool g_ever_loaded = false;
bool g_loaded = false;                                  // a quick save was just put in place
#ifdef TLS_TRUE60
// TLS_60=2: 60 only where there is room, else the game's 30 with in-between pictures. A step is late when the next picture comes more than 1.1 retraces
// after the last; 8 late ones of 40: 30 steps, for at least 3 s, and twice as long after each new failure (at most a minute). Back when a step's own work
// has stayed under 12 ms of the 16.7. TLS_60FLIP=N (tests): changes over at every N-th step, whatever the load; TLS_60SLOW=ms: a step is that much longer.
std::chrono::steady_clock::time_point step_begin{}, step_end{};          // the last step's work: from the picture before to its own
bool room_for_sixty(bool now) {
    static const int flip = std::getenv("TLS_60FLIP") ? std::atoi(std::getenv("TLS_60FLIP")) : 0;
    static bool sixty = true;
    static uint32_t bad = 0, n = 0, good = 0; static double hold = 3, work = 0;
    static std::chrono::steady_clock::time_point last{}, since{}, came{};
    const auto t = std::chrono::steady_clock::now();
    const double gap = std::chrono::duration<double, std::milli>(t - last).count(), mine = std::chrono::duration<double, std::milli>(step_end - step_begin).count();
    last = t;
    if (flip) { if (++n % flip == 0) sixty = !sixty; return sixty; }
    if (gap > 500 || gap < 0) { n = bad = good = 0; return sixty; }        // a load, a pause
    work += (mine - work) * 0.1;
    const double here = std::chrono::duration<double>(t - since).count();
    if (sixty) {
        if (!now) return sixty;                                          // (a cutscene: 30 anyway)
        if (gap > 18.4) ++bad;
        if (++n < 40) return sixty;
        if (bad >= 8) { hold = std::chrono::duration<double>(t - came).count() < 20 ? std::min(hold * 2, 60.0) : 3; sixty = false; since = t; good = 0; rt_log("true60: no room (%u of %u late, %.1f ms a step): 30 for %.0f s", bad, n, work, hold); }
        n = bad = 0;
    } else {
        good = work < 12 ? good + 1 : 0;
        if (here > hold && good > 45) { sixty = true; came = t; n = bad = 0; rt_log("true60: room again (%.1f ms a step)", work); }
    }
    return sixty;
}
struct Steps { Steps() { g_t60_steps = [] { return g_ever_loaded ? g_step : 0u; }; } } steps_since_load;      // tests only: true60/probe.cpp
// 0: the game's 30, 1: 60, 2: 60 where there is room. TLS_60 at the start, the menu's true-60 (no, yes, room) while it runs.
std::atomic<int> want_sixty{std::getenv("TLS_60") ? std::atoi(std::getenv("TLS_60")) : 0};
#ifdef __ANDROID__
const int has60 = setenv("TLS_HAS60", "1", 1);          // the menu asks for it: this program can
#endif
// TLS_60=1: 60 steps a second in play; cutscenes stay at 30. The target rate (+0x550 of the object at -0x6718(r13)) is the
// engine's own; the speed (+0x3A4) is left to the game, which changes it itself: the step is made shorter where it is read.
void t60_frame(PPCContext& c) {
    static bool wait = std::getenv("TLS_60FROM") != nullptr;      // tests: TLS_60FROM=slow: at 30 until the game first slows itself down (a move's slow motion), then as TLS_60 says
    if (wait) if (const uint32_t e = ld32(c.r[13] - 0x6718); e >= 0x80000000u && e < 0x94000000u && g_step > 1000) { const float v = as_f32(ld32(e + 0x3A4)); wait = !(v > 0.1f && v < 0.95f); }
    const int want60 = wait ? 0 : want_sixty.load(std::memory_order_relaxed);
    static bool on = false;                            // from the first wish for 60 on: switched off again, the steps are put back below
    on = on || want60 == 1 || want60 == 2;
    const bool loaded = g_loaded;
    g_loaded = false;
    if (!on && !loaded) return;
    const uint32_t o = ld32(c.r[13] - 0x6718);
    if (o < 0x80000000u || o >= 0x94000000u) return;
    if (!on) {                                         // a quick save made at 60 holds the 60: back to the game's own, once
        const uint32_t g2 = ld32(c.r[13] - 0x67E0);
        if (g2 < 0x80000000u || g2 >= 0x94000000u || ld32(o + 0x550) != 60 || ld32(g2 + 0xCC)) return;
        st32(o + 0x550, 30);
        st32(g2 + 0xCC, 1);
        rt_log("true60: the quick save was made at 60 steps; back to 30");
        return;
    }
    const uint32_t g = game_task(c);
    static const int fix = std::getenv("TLS_60FIX") ? std::atoi(std::getenv("TLS_60FIX")) : 7;
    static bool now = false;
    bool half = g && !in_event(c) && ld32(0x8087FE78) != 1;
    if (want60 != 1 && (want60 != 2 || !room_for_sixty(now))) { if (half && now && g_t60_tick) half = true; else half = false; }        // (down only after both halves of a step)
    if (half != now) {
        rt_log("true60: %s from step %u, rate %u, speed %g", half ? "60 steps" : "30 steps", g_step, ld32(o + 0x550), as_f32(ld32(o + 0x3A4)));
        now = half;
        g_t60_half = half && (fix & 4);
        static const bool all_shown = !std::getenv("TLS_60LOST");      // (tests: as it was, some pictures lost)
        video_sixty(half && all_shown);
        g_t60_sum = half && (fix & 2) ? 0.5 : 1;
        g_t60_len = half ? 0.5 : 1;
        g_t60_tick = ~0u;
    } else if (half && (fix & 1)) g_t60_tick = ~g_t60_tick;
    if (const uint32_t want = half ? 60 : 30; ld32(o + 0x550) != want) st32(o + 0x550, want);
    // the graphics object's "only at every second retrace" (+0xCC, read before and after each retrace)
    if (const uint32_t g2 = ld32(c.r[13] - 0x67E0); g2 >= 0x80000000u && g2 < 0x94000000u) {
        static uint32_t had = 1;
        if (const uint32_t v = ld32(g2 + 0xCC); half && v) { had = v; st32(g2 + 0xCC, 0); }
        else if (!half && !v && had) st32(g2 + 0xCC, had);
    }
}
// TLS_WORDS=81234567,8123...: these words of memory at every step into words.tsv (step, then each word in hex)
void t60_words() {
    static FILE* f = nullptr;
    static std::vector<uint32_t> at;
    static const char* list = std::getenv("TLS_WORDS");
    if (!list || !std::strcmp(list, "chars")) return;
    if (!f) {
        f = std::fopen("words.tsv", "wb");
        for (char* e; *list; list = *e == ',' ? e + 1 : e) { const unsigned long v = std::strtoul(list, &e, 16); if (e == list) break; at.push_back((uint32_t)v); }
        list = "";
    }
    if (!f) return;
    std::fprintf(f, "%u", g_step);
    for (uint32_t a : at) std::fprintf(f, "\t%08X", ld32(a));
    std::fputc('\n', f);
    if (g_step % 60 == 0) std::fflush(f);
}
// TLS_WORDS=chars: every figure (hunt.cpp says what one is) at every step into chars.tsv: step, address, class, +55C and +560 (what it does), place, turn
void t60_chars() {
    static const bool on = std::getenv("TLS_WORDS") && !std::strcmp(std::getenv("TLS_WORDS"), "chars");
    if (!on) return;
    static FILE* f = std::fopen("chars.tsv", "wb");
    static std::vector<uint32_t> who;
    static uint32_t n = 0;
    if (!f) return;
#ifdef TLS_TRUE60
    static FILE* rf = std::fopen("rate.tsv", "wb"); static int was = -1;      // from which step on the game runs 60 steps (1) or 30 (0: scenes)
    if (rf && was != (int)g_t60_half) { was = g_t60_half; std::fprintf(rf, "%u\t%d\n", g_step, was); std::fflush(rf); }
    static const std::string mem = std::string(",") + (std::getenv("TLS_MEMSTEP") ? std::getenv("TLS_MEMSTEP") : "") + ",";      // the memory at these steps, for runs without a quick save
    if (mem.size() > 2 && mem.find("," + std::to_string(g_step) + ",") != std::string::npos)
        if (FILE* m = std::fopen(("trace.txt." + std::to_string(g_step) + ".bin").c_str(), "wb")) { std::fwrite(host(0x80000000u), 1, 0x01800000u, m); std::fwrite(host(0x90000000u), 1, 0x04000000u, m); std::fclose(m); }
#endif
    if (n++ % 20 == 0) {
        who.clear();
        for (uint32_t a = 0x81000000u; a < 0x817FE000u; a += 0x20) if (ld32(a + 8) == 0x58544153u && ld32(a + 12) == 0x4B544147u && ld32(a) >= 0x80700000u) who.push_back(a);
    }
    for (uint32_t a : who) {
        const uint32_t vt = ld32(a);
        if (ld32(a + 8) != 0x58544153u || vt < 0x80700000u || vt >= 0x808A0000u) continue;
        const uint32_t t = ld32(vt), p = t >= 0x80700000u && t < 0x808A0000u ? ld32(t) : 0;
        char name[40] = {};
        for (int i = 0; p >= 0x80700000u && p < 0x808A0000u && i < 39 && ld8(p + i); ++i) name[i] = (char)ld8(p + i);
        if (!std::strstr(name, "Player") && !std::strstr(name, "Enemy") && !std::strstr(name, "Npc") && std::strncmp(name, "Em", 2)) continue;
        std::fprintf(f, "%u\t%08X\t%s\t%X\t%X", g_step, a, name, ld32(a + 0x55C), ld32(a + 0x560));
        for (uint32_t w : {0x528u, 0x52Cu, 0x530u, 0x538u, 0x7D8u}) std::fprintf(f, "\t%g", (double)as_f32(ld32(a + w)));
        std::fputc('\n', f);
    }
}
// TLS_COST=1: the processor cycles this thread (the game's own) used for each step into cost.tsv (step, cycles, cycles a ms).
// Cycles of the thread itself: another program on the same computer hardly changes them.
#ifdef _WIN32
extern "C" __declspec(dllimport) int __stdcall QueryThreadCycleTime(void*, unsigned long long*);
extern "C" __declspec(dllimport) void* __stdcall GetCurrentThread();
std::atomic<unsigned long long> draw_first{0}, draw_last{0};    // the thread's cycles at the step's first and last model
void t60_cost() {
    static const bool on = std::getenv("TLS_COST") != nullptr;
    if (!on) return;
    static FILE* f = std::fopen("cost.tsv", "wb");
    static unsigned long long was = 0;
    static const auto t0 = std::chrono::steady_clock::now();
    static const unsigned long long c0 = __builtin_ia32_rdtsc();
    unsigned long long now = 0;
    QueryThreadCycleTime(GetCurrentThread(), &now);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (f && was && now > was) std::fprintf(f, "%u\t%llu\t%.0f\t%lld\t%lld\n", g_step, now - was, ms > 1 ? (double)(__builtin_ia32_rdtsc() - c0) / ms : 0.0,
                                             draw_first ? (long long)(draw_first - was) : -1ll, draw_first ? (long long)(draw_last - was) : -1ll);
    draw_first = 0;
    if (f && g_step % 60 == 0) std::fflush(f);
    was = now;
}
#else
void t60_cost() {}
#endif
#endif
// ---- the picture's effects, each to be left out by the menu (default: the game's own look)
// The screen effects are objects that fn_800A9558 queues for each picture; what draws one is the word at +0x10 of its table. Left out, that
// word names the game's own empty function (80046218), which stands in the word beside it anyway. The characters' shadows on the ground have
// a switch of their own (+0x410 of the object at -0x6718(r13)): 1, as the game has it, simple ones; 0: of the whole figure.
// Before a quick save everything is as the game had it: a state made with an effect left out is no different from any other.
struct Look { const char *name, *code; uint32_t slot, draws; };      // the setting's name; what the tests call it (where the object lies)
constexpr Look kLook[] = {
    {"depth-blur", "look-09C", 0x80778DC8, 0x800AC6DC}, {"colour-grading", "look-1C8", 0x80778D48, 0x800AAE2C},
    {"light-rays", "look-2C4", 0x80778E48, 0x800AF544}, {"glow", "look-058", 0x80778CF0, 0x800A9E64},
    {"", "look-118", 0x80778E88, 0x800AFFEC}, {"", "look-33C", 0x80778D88, 0x800ABD94},      // no menu switch: never seen to change a picture
    {"", "look-340", 0x80778EC8, 0x800B105C}, {"", "look-428", 0x80778E08, 0x800AD834},
};
constexpr int kShadows = std::size(kLook);
std::atomic<uint32_t> look_off{0};                     // a bit for each that is left out; kShadows: the shadows
uint32_t look_shadows = 0;                             // what the game had there
bool look_option(const std::string& name, const std::string& v) {
#ifdef TLS_TRUE60
    if (name == "true-60") { want_sixty = v == "yes" ? 1 : v == "room" ? 2 : 0; return true; }
#endif
    int i = 0;
    while (i < kShadows && name != kLook[i].code && (!*kLook[i].name || name != kLook[i].name)) ++i;
    if (i == kShadows && name != "shadows") return false;
    if (v == "no" || v == "detailed") look_off |= 1u << i; else look_off &= ~(1u << i);
    return true;
}
void look_put(PPCContext& c, bool as_the_game) {
    const uint32_t off = as_the_game ? 0 : look_off.load();
    static uint32_t is = 0;                            // what is left out in the game's memory now, as far as known
    if (!off && !is) return;
    for (int i = 0; i < kShadows; ++i) {
        const uint32_t now = ld32(kLook[i].slot), want = off >> i & 1 ? 0x80046218u : kLook[i].draws;
        if (now != want && (now == 0x80046218u || now == kLook[i].draws)) st32(kLook[i].slot, want);
    }
    if (const uint32_t o = ld32(c.r[13] - 0x6718); o >= 0x80000000u && o < 0x94000000u) {
        if (off >> kShadows & 1) { if (const uint32_t v = ld32(o + 0x410)) { look_shadows = v; st32(o + 0x410, 0); } }
        else if (is >> kShadows & 1 && look_shadows && !ld32(o + 0x410)) st32(o + 0x410, look_shadows);
    }
    is = off;
}
void swap_frame(PPCContext& c) {
    if (hitch_on) {
        int64_t now = now_us(), last = swap_at.exchange(now);
        uint32_t n = swaps.fetch_add(1) + 1;
        if (last && now - last > 60000) rt_log("hitch: frame %u took %.1f ms", n, (now - last) / 1000.0);
    }
    if (peek_on) peek(c);
    frame_mode(c);
#ifdef TLS_TRUE60
    static const int slow60 = std::getenv("TLS_60SLOW") ? std::atoi(std::getenv("TLS_60SLOW")) : 0;
    if (slow60) { const auto u = std::chrono::steady_clock::now() + std::chrono::milliseconds(slow60); while (std::chrono::steady_clock::now() < u) std::this_thread::yield(); }
    step_end = std::chrono::steady_clock::now();
#endif
    ring("swap", c);
    o_swap(c);
    ring("swap>", c);
    if (ahead) return;
    ppc_call_indirect(c, kOSDisableInterrupts);
    uint32_t level = c.r[3];
    while (ring_count() > 0) {                         // asleep with interrupts off, as the SDK means it
        c.r[3] = kRingQueue;
        ppc_call_indirect(c, kOSSleepThread);
    }
    c.r[3] = level;
    ppc_call_indirect(c, kOSRestoreInterrupts);
    ++g_step;
#ifdef TLS_TRUE60
    t60_cost();
    t60_words();
    t60_chars();
    t60_frame(c);
    if (g_t60_probe) g_t60_probe(c);
    step_begin = std::chrono::steady_clock::now();
#endif
#ifdef TLS_WATCHING
    // TLS_SPEED=0.5: the game's own speed (+0x3A4), wherever the game has it at 1: who follows it moves half as far
    static const char* slower = std::getenv("TLS_SPEED");
    static const float speed = slower ? (float)std::atof(slower) : 1.0f;
    if (const uint32_t o = ld32(c.r[13] - 0x6718); slower && o >= 0x80000000u && o < 0x94000000u && ld32(o + 0x3A4) == 0x3F800000u) st32(o + 0x3A4, as_u32(speed));
#endif
#ifdef TLS_WATCHING
    wt_frame(g_step);
#endif
    // the picture is out and the next not begun: the moment for a snapshot (snap.h; it may not return from here)
    look_put(c, true);
    snap_point(c, in_event(c) ? "not during a cutscene" : nullptr);
    look_put(c, false);
}

// The engine's own wait (at most one frame queued) enables interrupts and
// then sleeps: here a pending interrupt is taken right there, and a frame
// that leaves the ring then wakes no one. With nothing left to leave, the
// game slept for good (seen once under load, after its third frame, and at
// once with the wait above). The ring's queue is woken at every retrace too:
// a lost wake-up costs a retrace at most.
void post_retrace(PPCContext& c) {
    ring("post", c);
    o_post(c);
    c.r[3] = kRingQueue;
    ppc_call_indirect(c, kOSWakeupThread);
}

// The equipment's textures (the bodies') are made at load time: the GP
// composes them (atn::TextureComposite), GXCopyTex puts them in RAM as
// RGBA8, and the CPU turns that copy's tiles into rows in place
// (atnTex_Unswizzle), merges an alpha mask and compresses it to CMPR
// (atnTex_CompressCopy). wiikit keeps EFB copies on the host GPU: the copy's
// bytes are written into RAM before the game first reads them, or the
// bodies come out black. (The mask is a texture from the disc: no copy.)
PPCFunc o_unswizzle, o_composite;
void unswizzle(PPCContext& c) {                       // (data, format, w, h)
    gx_copy_to_ram(c.r[3] & 0x3FFFFFFF);
    o_unswizzle(c);
}

// The freeze at the third frame. Two loaders (8059DC64, and the one after
// it) start a read with 80046398 as its callback, then clear the flag that
// callback sets (-0x6840(r13)), then wait for it, a frame's sleep at a time
// (80046228). No disc answers between the call's return and the store; here
// the read may be done before DVDReadAsync returns, its flag is wiped and
// the game waits for good. That the read is done is remembered here, and
// the wait puts back a flag that was wiped.
// TLS_READRACE=1 makes each of these reads end that early (to test this);
// TLS_NOREADFIX=1 leaves the flag wiped.
constexpr uint32_t kReadDone = 0x80046398;
PPCFunc o_read, o_read_done, o_read_wait;
bool read_done = false;
uint32_t read_result = 0;
void read_async(PPCContext& c) {
    static const bool early = std::getenv("TLS_READRACE") != nullptr;
    const bool ours = c.r[7] == kReadDone;
    if (ours) read_done = false;
    o_read(c);
    if (!ours || !early) return;
    PPCContext at = c;                                 // the interrupt is taken here, the call's result kept
    for (int i = 0; i < 500 && !read_done; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        PPC_POLL(at);
    }
    rt_log("read race: the read %s before the call returned", read_done ? "ended" : "did not end");
}
void read_done_cb(PPCContext& c) {
    read_result = c.r[3];
    read_done = true;
    o_read_done(c);
}
void read_wait(PPCContext& c) {
    static const bool off = std::getenv("TLS_NOREADFIX") != nullptr;
    const uint32_t flag = c.r[13] - 0x6840, result = c.r[13] - 0x683C;
    if (!off && (c.lr == 0x8059DCE8 || c.lr == 0x8059DE04) && read_done && !ld32(flag)) {
        rt_log("a disc read ended before the game waited for it: its flag put back");
        st32(result, read_result);
        st32(flag, 1);
        return;
    }
    o_read_wait(c);
}

// The game's own mode: the game task (-0x6290(r13)) has +0x54E4 at 8 while an
// event (a cutscene) runs. Its two routines, 80371334 (an event begins) and
// 80371674 (it ends), set it; they also set the time to dimming, which is
// what the 60 fps cheat reads as its cutscene flag (8087FE78).
PPCFunc o_event_on, o_event_off, o_game_task, o_strap, o_strap_draw, o_calendar, o_on_screen, o_perspective, o_lookup, o_frustum, o_camera, o_shadow;
uint32_t game_task(PPCContext& c) {
    uint32_t g = ld32(c.r[13] - 0x6290);
    return g >= 0x80000000u && g < 0x94000000u ? g : 0;
}
bool in_event(PPCContext& c) {
    uint32_t g = game_task(c);
    return g && ld32(g + 0x54E4) == 8;
}
uint32_t frames = 0;                                   // the game's frames so far
void event_on(PPCContext& c) {
    uint32_t m = ld32(0x8087F540), e = m ? ld32(m + 0x70) : 0;
    rt_log("event: begins, frame %u, %.2f s (ev%04d)", frames, os_tb_now() / 60750000.0, e ? (int)ld32(e + 0x190) : -1);
    o_event_on(c);
}
void event_off(PPCContext& c) {
    rt_log("event: ends, frame %u, %.2f s", frames, os_tb_now() / 60750000.0);
    o_event_off(c);
}

// TLS_FIND=9000: where memory holds that number when play begins after a
// cutscene, and which of those places change after (debugging)
void find_value(bool event) {
    static const char* s = std::getenv("TLS_FIND");
    if (!s) return;
    static const uint32_t want = (uint32_t)std::atol(s);
    static bool seen = false;
    static int age = 0;
    struct Hit { uint32_t at, v; char kind; };
    static std::vector<Hit> hits;
    if (event) { seen = true; age = 0; hits.clear(); return; }
    if (!seen) return;
    ++age;
    if (age == 3) {
        float f = (float)want;
        uint32_t fb;
        std::memcpy(&fb, &f, 4);
        for (uint32_t base : {0x80000000u, 0x90000000u})
            for (uint32_t a = base, e = base + (base == 0x80000000u ? 0x01800000u : 0x04000000u); a < e; a += 4) {
                uint32_t v = ld32(a);
                if (v == want || v == fb) hits.push_back({a, v, v == want ? (char)105 : (char)102});
            }
        rt_log("find: %zu places hold %u", hits.size(), want);
        for (Hit& h : hits) rt_log("find: %08X (%c) around %08X %08X [] %08X %08X", h.at, h.kind, ld32(h.at - 8), ld32(h.at - 4), ld32(h.at + 4), ld32(h.at + 8));
    }
    if (age > 3 && age % 30 == 0)
        for (Hit& h : hits)
            if (uint32_t v = ld32(h.at); v != h.v) {
                float f;
                std::memcpy(&f, &v, 4);
                rt_log("find: %.2f s: %08X (%c) %u / %.1f; around %08X %08X [] %08X %08X", os_tb_now() / 60750000.0, h.at, h.kind, v, f,
                       ld32(h.at - 8), ld32(h.at - 4), ld32(h.at + 4), ld32(h.at + 8));
                h.v = v;
            }
}

// TLS_FIGHT="60000:3,183": tests only. In play, whoever has 60000 health at
// most loses 3% of it a second, down to one point (a real hit must end it;
// 60000:-3 goes to nothing), and the others named keep theirs full. A
// character's health is a float; its most comes 0xA8 on as a number, then 100.
void fight_help(bool event) {
    static const char* s = std::getenv("TLS_FIGHT");
    if (!s) return;
    struct Who { uint32_t at, most; double drain; };
    static uint32_t age = 0;
    static std::vector<Who> who;
    static bool seen = false;                          // a cutscene: the fight comes after one
    if (event) { seen = true; age = 0; who.clear(); return; }
    if (!seen) return;
    auto num = [](uint32_t a) { uint32_t v = ld32(a); float x; std::memcpy(&x, &v, 4); return x; };
    auto put = [](uint32_t a, float x) { uint32_t v; std::memcpy(&v, &x, 4); st32(a, v); };
    if (age == 2)
        for (uint32_t a = 0x80800000u; a < 0x817FF000u; a += 4) {
            uint32_t m = ld32(a + 0xA8);
            if (!m || m > 100000 || ld32(a + 0xAC) != 100 || num(a) != (float)m) continue;
            for (const char* p = s; *p;) {
                char* e;
                uint32_t x = (uint32_t)std::strtoul(p, &e, 10);
                double drain = *e == ':' ? std::strtod(e + 1, &e) : 0;
                if (x == m) who.push_back({a, m, drain});
                p = *e == ',' ? e + 1 : e + std::strlen(e);
            }
        }
    // TLS_FIGHTEND=S: S seconds in, the area's flag 249, which its script takes for the boss's death
    static const char* over = std::getenv("TLS_FIGHTEND");
    static bool ended = false;
    if (uint32_t g = ld32(0x8087F430); over && !ended && age >= 30u * (uint32_t)std::atoi(over) && g) {
        ended = true;
        st32(g + 0x50E4 + 4 * 249, 1);
        rt_log("fight: %.1f s: ended by the test (flag 249)", os_tb_now() / 60750000.0);
    }
    if (age++ % 150 == 2)
        for (Who& w : who) rt_log("fight: %.1f s: %08X has %.0f of %u", os_tb_now() / 60750000.0, w.at, num(w.at), w.most);
    for (Who& w : who) {
        if (ld32(w.at + 0xAC) != 100) continue;        // gone
        float h = num(w.at), d = (float)(w.most * std::fabs(w.drain) / 100 / 30);
        if (w.drain == 0 && h > 0) put(w.at, (float)w.most);
        else if (w.drain > 0 && h > 1) put(w.at, std::max(1.0f, h - d));
        else if (w.drain < 0 && h > 0) put(w.at, std::max(0.0f, h - d));
    }
}

void frame_mode(PPCContext& c) {
    ++frames;
    // TLS_COUNT=1: the time at every 30th frame, whatever is loaded meanwhile (tests: a standstill is a gap in these)
    static const bool count = std::getenv("TLS_COUNT") != nullptr;
    if (count && frames % 30 == 0) rt_log("count: %u at %.2f", frames, os_tb_now() / 60750000.0);
    static bool was = false, apart = false;
    bool e = in_event(c), dim = ld32(0x8087FE78) == 1;
    video_set_scene(e);
    if (e != was) {
        uint32_t m = ld32(0x8087F540), v = m ? ld32(m + 0x70) : 0;
        slow_break(e ? "a cutscene began" : "a cutscene ended", 2);
        rt_log("event: mode %s from frame %u, %.2f s (ev%04d)", e ? "cutscene" : "play", frames, os_tb_now() / 60750000.0, v ? (int)ld32(v + 0x190) : -1);
    }
    if ((e != dim) != apart) { apart = e != dim; rt_log("event: 8087FE78 %s the game's mode, frame %u", apart ? "disagrees with" : "agrees with", frames); }
    was = e;
    // the place the game is in or going to, by its numbers: kind, number, area, chapter
    static uint32_t place[4] = {};
    if (uint32_t g = game_task(c)) {
        uint32_t p[4];
        for (int i = 0; i < 4; ++i) p[i] = ld32(g + 0x48 + 4 * i);
        // TLS_GOTO="2,2,6>5": tests only. A saved game that goes on in that area goes to the other one instead, with its own party.
        if (static const char* to = std::getenv("TLS_GOTO"); to) { int k, n, from, area; if (std::sscanf(to, "%d,%d,%d>%d", &k, &n, &from, &area) == 4 && p[0] == (uint32_t)k && p[1] == (uint32_t)n && p[2] == (uint32_t)from) { st32(g + 0x50, p[2] = (uint32_t)area); to = nullptr; rt_log("place: changed by the test"); } }
        if (std::memcmp(p, place, sizeof p) && p[0] < 100 && p[3] < 10000000) {
            std::memcpy(place, p, sizeof p);
            rt_log("place: %d,%d,%d,%d from frame %u, %.2f s", (int)p[0], (int)p[1], (int)p[2], (int)p[3], frames, os_tb_now() / 60750000.0);
            video_set_place(std::to_string(p[0]) + "," + std::to_string(p[1]) + "," + std::to_string(p[2]) + "," + std::to_string(p[3]));
        }
    }
    find_value(e);
    fight_help(e);
    if (!peek_on) return;
    // the task's place: its option's copy (+0x48), and the place it is in or going to (+0x5504)
    static uint32_t old[24];
    uint32_t g = game_task(c), now[24] = {};
    for (int i = 0; g && i < 9; ++i) now[i] = ld32(g + 0x48 + 4 * i);
    for (int i = 0; g && i < 13; ++i) now[9 + i] = ld32(g + 0x5508 + 4 * i);
    now[22] = g ? ld32(g + 0x5538) : 0;
    now[23] = g ? ld32(g + 0x10D0) : 0;
    if (!std::memcmp(old, now, sizeof now)) return;
    std::memcpy(old, now, sizeof now);
    std::string t;
    for (int i = 0; i < 24; ++i) { char b[16]; std::snprintf(b, sizeof b, i == 9 || i == 22 ? " | %d" : " %d", (int32_t)now[i]); t += b; }
    rt_log("place: frame %u:%s", frames, t.c_str());
}
// TLS_SCENE="2,4,3,101000,-1,1": tests only. New Game starts there in place
// of 2,4,1,101000,-1,1: kind (2 a dungeon), number, area, chapter, then two
// more words of GameTask::Option. The story up to there has not happened.
}  // namespace
bool g_scene_begun = false;                            // for widetest.cpp: the title is left
namespace {
void game_start(PPCContext& c) {
    static const char* scene = std::getenv("TLS_SCENE");
    // the title leaves the start in a record at 807C8458: {pending, the option, ...}; with it the argument is not used
    if (uint32_t o = ld32(0x807C8458) ? 0x807C845Cu : c.r[4]) {
        int32_t v[9];
        for (int i = 0; i < 9; ++i) v[i] = (int32_t)ld32(o + 4 * i);
        if (scene && v[0] == 2 && v[1] == 4 && v[2] == 1 && v[3] == 101000) {
            const char* p = scene;
            for (int i = 0; i < 9 && *p; ++i) {
                char* e;
                long x = std::strtol(p, &e, 10);
                if (e == p) break;
                st32(o + 4 * i, (uint32_t)(v[i] = (int32_t)x));
                p = *e ? e + 1 : e;
            }
        }
        // TLS_FLAGS="1:1000:50,...": up to 8 flags the game sets for this start, in the record's own
        // slots {0 the area's / 1 the game's, number, value}. The game's 1000 is the chapter's step.
        static const char* flags = std::getenv("TLS_FLAGS");
        for (uint32_t i = 0, q = 0x807C8490; flags && *flags && o == 0x807C845C && i < 8; ++i, q += 12) {
            int t, n, x, used = 0;
            if (std::sscanf(flags, "%d:%d:%d%n", &t, &n, &x, &used) != 3) break;
            st32(q, (uint32_t)t), st32(q + 4, (uint32_t)n), st32(q + 8, (uint32_t)x);
            rt_log("scene: flag %d:%d = %d", t, n, x);
            flags += used;
            if (*flags == ',') ++flags;
        }
        g_scene_begun = true;
        rt_log("scene: %d,%d,%d,%d,%d,%d,%d,%d,%d", v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8]);
    }
    o_game_task(c);
}

// OSTicksToCalendarTime(ticks, out): the date in a save, and nothing else of the game's own. After a quick load the game's clock goes
// on from the quick save, so a save made then had that day's date, and "Continue" could stand on another slot than the newest.
// Only forwards: when the device's clock goes back (summer time ends), a save must not look older than the one before it.
// The clock itself stays as it is: play time and the game's timers count on it. Not in tests that compare two runs.
// WIIKIT_WIDE: every camera's perspective is built here (fn_805F94B0: matrix, angle, shape, near, far). One that has the shape of a 16:9 picture
// (1.7778, or 1.6593 in the game's 448 of 480 lines) gets the wider one: it shows more at the sides, and the game leaves out less there. Nothing of it
// is kept in the game's memory, so a quick save is the same with and without.
double wider(double a) {
    const float w = video_wide();
    return w > 0 && (std::fabs(a * 9 / 16 - 1) < 0.01 || std::fabs(a * 9 / 16 * 480 / 448 - 1) < 0.01) ? (double)(float)(a * w * 9 / 16) : a;
}
void perspective(PPCContext& c) { c.f[2] = wider(c.f[2]); o_perspective(c); }
// Two more are built from the same angle and shape: where on the screen a point of the world lies, for what is looked up in a picture of the screen (shadows,
// reflections in a floor: fn_800D5D00, the SDK's light perspective), and the six sides of what a camera sees (fn_8004F50C), by which things are left out.
float lookup_tall(double shape, double degrees);
void lookup(PPCContext& c) { c.f[1] = lookup_tall(c.f[2], c.f[1]); c.f[2] = wider(c.f[2]); o_lookup(c); }
// The game leaves a figure out a little before it is out of the picture, as at the old edge; on a wider picture that is seen, so its view reaches further.
void frustum(PPCContext& c) {
    static const double more = std::getenv("WIIKIT_WIDEMORE") ? std::atof(std::getenv("WIIKIT_WIDEMORE")) : 1.15;
    const double a = c.f[2], b = wider(a); c.f[2] = b != a ? (double)(float)(b * more) : a; o_frustum(c);
}
// The light that makes the shadows has a flat view of the figures (fn_800B79E4 fits it to them, step by step; its box is then at +354 of the object for
// the picture): the renderer must not take it for a sign.
void shadow(PPCContext& c) {
    o_shadow(c);
    auto f = [](uint32_t a) { const uint32_t v = ld32(a); float x; std::memcpy(&x, &v, 4); return x; };
    const uint32_t o = ld32(c.r[13] - 0x670C); const float y = f(o + 0x354) - f(o + 0x358), x = f(o + 0x360) - f(o + 0x35C);
    if (x != 0 && y != 0) video_light_view(2 / x, 2 / y);
}
// Tests only (widetest.cpp, a shape below 0): the same wide view by the game's own means. It is left at 16:9 and its cameras get a larger angle, so that
// all it works out from them fits; the middle of that picture, 16:9 by the shape, must show what the wider picture shows.
}  // namespace
float g_wide_tall = 0;
namespace {
float lookup_tall(double shape, double degrees) {
    const bool full = std::fabs(shape * 9 / 16 - 1) < 0.01 || std::fabs(shape * 9 / 16 * 480 / 448 - 1) < 0.01;
    return g_wide_tall > 1 && full ? (float)(2 * std::atan(std::tan(degrees / 360 * 3.14159265) * g_wide_tall) * 180 / 3.14159265) : (float)degrees;
}
// The large heap: a block handed out by fn_8022B848 (the heap, alignment, how much), freed by fn_8022B114 (the heap, the block). A picture the
// GPU made there before is none any more, which a quick save has to know (gx_gone): put into it, it lay over the heap's own links, and
// the game loaded from it went wrong as soon as it asked for memory there.
PPCFunc o_give = nullptr, o_free = nullptr;
uint32_t block_end(uint32_t p) {                       // of the large heap's blocks: 8 bytes before them the size, and the next one says it is there
    if (p < 0x90000008u || p >= 0x94000000u || p & 7) return 0;
    const uint32_t n = ld32(p - 4) & ~7u, next = p - 8 + n;
    return n >= 16 && n < 0x4000000u && next < 0x93FFFFF8u && ld32(next + 4) & 1 ? next : 0;
}
const bool say_gone = std::getenv("WIIKIT_SNAPTELL") != nullptr;
void give(PPCContext& c) {
    const uint32_t how = c.r[4], size = c.r[5];
    o_give(c);
    const uint32_t p = c.r[3];
    if (!p) return;
    const int n = gx_gone(p, p + std::max(size, 1u));
    if (n && say_gone) rt_log("gone: %d at %08X, handed out, %X, %X, block to %08X", n, p, how, size, block_end(p));
}
void freed(PPCContext& c) {
    const uint32_t p = c.r[4], end = p ? block_end(p) : 0;
    if (p) { const int n = gx_gone(p, end); if (n && say_gone) rt_log("gone: %d at %08X, freed, block to %08X", n, p, end); }
    o_free(c);
}
void camera(PPCContext& c) {                           // fn_8004B378: a camera (r3) works out its matrices; +4 kind, +50 angle, +54 shape
    const uint32_t cam = c.r[3];
    uint32_t was = 0;
    if (g_wide_tall > 1 && ld32(cam + 4) == 0) {
        const uint32_t sh = ld32(cam + 0x54); float a, shape; was = ld32(cam + 0x50); std::memcpy(&a, &was, 4); std::memcpy(&shape, &sh, 4);
        if (a > 0.05f && a < 2.5f && (std::fabs(shape * 9 / 16 - 1) < 0.01f || std::fabs(shape * 9 / 16 * 480 / 448 - 1) < 0.01f)) {
            const float b = 2 * std::atan(std::tan(a / 2) * g_wide_tall); uint32_t v; std::memcpy(&v, &b, 4); st32(cam + 0x50, v);
        } else was = 0;
    }
    o_camera(c);
    if (was) st32(cam + 0x50, was);
}
// WIIKIT_WIDE: where a point of the world is on the screen (fn_800BFAC8: out, camera, point; x in the flat picture's units). The renderer draws
// flat things squeezed to the middle, so what is pinned to a figure (damage, names, marks) needs its x moved out by as much. Not with a camera that
// has kept 16:9 (its picture is squeezed too), nor for the three effects that look the place up in the finished picture.
void on_screen(PPCContext& c) {
    const uint32_t out = c.r[3], cam = c.r[4], from = (uint32_t)c.lr, sp = c.r[1];
    o_on_screen(c);
    const float w = video_wide(); if (w <= 0) return;
    auto f = [](uint32_t a) { const uint32_t v = ld32(a); float x; std::memcpy(&x, &v, 4); return x; };
    const float shape = f(cam + 0x1A0) / f(cam + 0x18C);                       // the camera's own
    const bool effect = (from >= 0x800AEF68 && from < 0x800AF544) || (from >= 0x800B47AC && from < 0x800B5528) || (from >= 0x80235BF8 && from < 0x8023686C);
    const bool move = !effect && (std::fabs(shape / w - 1) < 0.02f || std::fabs(shape / (w * 448 / 480) - 1) < 0.02f) && !(std::getenv("WIIKIT_WIDEPIN") && *std::getenv("WIIKIT_WIDEPIN") == '0');
    static std::set<uint64_t> seen;
    if (seen.insert((uint64_t)from << 32 | (uint32_t)std::lround(shape * 100)).second) rt_log("wide: a place on the screen asked from %08X, camera %.4f, %s", from, shape, move ? "moved" : "as it is");
    if (!move) return;
    const float mid = f(sp - 0x50 + 8) + f(sp - 0x50 + 16) / 2;                 // the middle of the viewport it has just read
    const float x = mid + (f(out) - mid) * w / (16.0f / 9); uint32_t v; std::memcpy(&v, &x, 4); st32(out, v);
}

void calendar(PPCContext& c) {
    static const bool same = std::getenv("TLS_TRACE") || std::getenv("TLS_PRESS") || std::getenv("TLS_OLDDATE");
    const uint64_t t = (uint64_t)c.r[3] << 32 | c.r[4], now = ppc_timebase();
    const int64_t behind = os_date_behind(), second = 60750000;
    if (!same && behind > 3 * second && now - t < 60ull * second) {
        const uint64_t u = t + (uint64_t)behind;
        rt_log("the date: %lld s later than the game's clock has it", (long long)(behind / second));
        c.r[3] = (uint32_t)(u >> 32);
        c.r[4] = (uint32_t)u;
    }
    o_calendar(c);
}

// The Wii's wrist strap warning (StrapTask) before the title: left out, as
// there is no strap. Its step (+48): 1 fades in, 0 waits for a button or 600
// frames, 2 fades out and at the 15th frame (+4C) hands over to the title. It
// starts at that last frame, and draws nothing. It waits for no files.
// TLS_STRAP=1 keeps it, and so do scripted buttons, whose times count on it.
bool strap_shown() {
    static const bool shown = std::getenv("TLS_STRAP") ? *std::getenv("TLS_STRAP") == '1' : std::getenv("WIIKIT_PAD") != nullptr;
    return shown;
}
void strap_step(PPCContext& c) {
    const uint32_t task = c.r[3], step = ld32(task + 0x48);
    if (!strap_shown() && (step == 0 || step == 1)) {
        rt_log("start: the wrist strap warning is left out");
        st32(task + 0x48, 2);
        st32(task + 0x4C, 14);
    }
    o_strap(c);
}
void strap_draw(PPCContext& c) { if (strap_shown()) o_strap_draw(c); }

void install() {
    snap_set_layer([](Snap& s) { s(read_done, read_result); if (s.in) { g_step = 0; g_loaded = g_ever_loaded = true; } });
    // A quick save remembers that the game has its save file: the game makes one, all zeros, as a new game begins, and later only
    // writes slots into it. Where there is none (only the quick saves were moved, or the file was removed), the next save would
    // be a lone slot, which the game calls corrupted. 17 slots of 79200 bytes and the heads.
    ios_snap_needs("/title/00010000/534c5350/data/savedata.dat", 1348992);
    video_game_option = look_option;                   // the menu's switches for the picture's effects
    if (const char* e = std::getenv("LASTSTORY_LOOK"))  // "glow shadows": those that are not as the game has them
        for (std::string all = e; !all.empty();) {
            const size_t n = all.find(' ');
            if (const std::string one = all.substr(0, n); !one.empty()) look_option(one, "no");
            all = n == std::string::npos ? "" : all.substr(n + 1);
        }
    o_give = ppc_hook("fn_8022B848", give);
    o_free = ppc_hook("fn_8022B114", freed);
    o_strap = ppc_hook("fn_805A6468", strap_step);
    o_strap_draw = ppc_hook("fn_805A6610", strap_draw);
    o_calendar = ppc_hook("fn_805F6090", calendar);
    if (std::getenv("TLS_WIDETEST")) o_camera = ppc_hook("fn_8004B378", camera);
    if (video_wide() > 0 || std::getenv("TLS_WIDETEST")) o_on_screen = ppc_hook("fn_800BFAC8", on_screen), o_perspective = ppc_hook("fn_805F94B0", perspective), o_lookup = ppc_hook("fn_800D5D00", lookup), o_frustum = ppc_hook("fn_8004F50C", frustum), o_shadow = ppc_hook("fn_800B79E4", shadow);
    o_event_on = ppc_hook("fn_80371334", event_on);
    o_event_off = ppc_hook("fn_80371674", event_off);
    o_game_task = ppc_hook("fn_80365708", game_start);
    o_read = ppc_hook("DVDReadAsync", read_async);
    o_read_done = ppc_hook("fn_80046398", read_done_cb);
    o_read_wait = ppc_hook("fn_80046228", read_wait);
    o_unswizzle = ppc_hook("atnTex_Unswizzle", unswizzle);
    o_swap = ppc_hook("atnGfx_SwapFrame", swap_frame);
    o_post = ppc_hook("atnGfx_PostRetrace", post_retrace);
    // The game plays with the Classic Controller (or the Remote and Nunchuk,
    // which wiikit has no Nunchuk for); it learns of controllers from KPAD's
    // connect callback, which wiikit calls for a game of the Classic.
    wpad_set_classic(true);
    if (hitch_on) {
        std::thread(hitch_watch).detach();
        o_composite = ppc_hook("atnTex_Composite", [](PPCContext& c) {
            int64_t t0 = now_us();
            o_composite(c);
            rt_log("hitch: an equipment texture composed in %.1f ms", (now_us() - t0) / 1000.0);
        });
    }
    if (!gfxtrace) return;
    o_bp = ppc_hook("atnGfx_BreakPtCallback", [](PPCContext& c) { ring("bp", c); o_bp(c); ring("bp>", c); });
    o_pre = ppc_hook("atnGfx_PreRetrace", [](PPCContext& c) { ring("pre", c); o_pre(c); });
}

RtGameLayer layer("The Last Story", install);

}  // namespace
#ifdef TLS_TRUE60
// TLS_RAND=1: who draws random numbers, and how often, into rand.tsv: the address after the call, how many (a chance taken anew at every step comes twice as often at 60)
T60_OUT void t60_rand(uint32_t from) {
    if (g_t60_random) { g_t60_random(); return; }
    static const bool on = std::getenv("TLS_RAND") != nullptr;
    if (!on) return;
    static std::map<uint32_t, uint32_t> n;
    static uint32_t all = 0, told = 0;
    ++n[from]; ++all;
    if (g_step < told + 60) return;
    told = g_step;
    if (FILE* f = std::fopen("rand.tsv", "wb")) { for (auto& [a, k] : n) std::fprintf(f, "%08X\t%u\n", a, k); std::fclose(f); }
}
// A place drawn by chance in every step ("holdv", patch60.py): the step between gets the one of the whole step before it, each object its own.
// The game's scripts count time in their own variables: "add 1", carried out at every step. The program sees it by the variable having been raised or lowered by a few at the step just
// before as well; then the step between does not count. (Something counted once, a thing picked up, a figure beaten, is counted at once, on either kind of step.)
// (kept = the second kind of variable, 4096 of them, the ones that go into the save)
static uint32_t last[0x1100], before[0x1100], row[0x1100];
static bool t60_counted(uint32_t var) { return var < 0x1100 && row[var] && last[var] + 1 >= g_step; }      // (at this step or the one before)
T60_OUT bool t60_again(uint32_t manager, uint32_t var, uint32_t to, bool kept) {
    if (var > (kept ? 0xFFFu : 0xFFu) || manager < 0x80000000u || manager >= 0x94000000u) return false;
    const int32_t by = (int32_t)(to - ld32(manager + var * 4 + (kept ? 0x10E4 : 0x50E4)));
    if (!by || by > 4 || by < -4) return false;
    if (kept) var += 0x100;
    if (last[var] != g_step) { before[var] = last[var]; last[var] = g_step; row[var] = before[var] + 1 == g_step ? row[var] + 1 : 0; if (row[var] == 60) rt_log("script: variable %s%u is counted at every step (by %d, now %u, step %u)", kept ? "k" : "", kept ? var - 0x100 : var, by, to, g_step); }
    return !g_t60_tick && before[var] + 1 == g_step;
}
// A number put into a variable outright, or counted once: nothing but the log of the tests (TLS_SCRIPTLOG=1: script.tsv).
FILE* script_log() { static FILE* f = std::getenv("TLS_SCRIPTLOG") ? std::fopen("script.tsv", "wb") : nullptr; return f; }
T60_OUT void t60_put(uint32_t var, uint32_t to, uint32_t op, bool kept) {
    if (FILE* f = script_log()) { std::fprintf(f, "%u\t%d\tput\t%s%u\t%d\top %u\n", g_step, g_t60_tick ? 1 : 0, kept ? "k" : "", var, (int)to, op); std::fflush(f); }
}
// "Is variable N equal to V?" A variable that counts time keeps each number for two steps at 60, so what the script does at that number would be done twice
// (a talk said twice). Equal is it only at the first of the two; asked again in the same step, the answer stays. One that is not being counted now is left alone.
struct Asked { uint32_t who, var, op, with, value, from; };
static Asked t60_ask{};
T60_OUT void t60_asks(uint32_t who, uint32_t kind, uint32_t var, uint32_t op, uint32_t with, uint32_t value, uint32_t from) { t60_ask = {who, var + (kind == 1 ? 0x100 : 0), op, with, value, from}; }
T60_OUT uint32_t t60_asked(uint32_t yes) {
    static const bool old = std::getenv("TLS_SCRIPTOLD") != nullptr;      // (tests: as it was)
    struct K { uint32_t who, var, value, from, step, twice; };
    static K kept[64]; static uint32_t next = 0;
    const Asked& q = t60_ask;
    uint32_t r = yes;
    if (yes && q.op == 5 && g_t60_half) {
        K* k = std::find_if(kept, kept + 64, [&](const K& x) { return x.who == q.who && x.var == q.var && x.value == q.value && x.from == q.from; });
        if (k == kept + 64) { k = &kept[next++ & 63]; *k = {q.who, q.var, q.value, q.from, 0, 0}; }
        if (k->twice == g_step && g_step) r = 0;
        else if (k->step + 1 == g_step && t60_counted(q.var)) { k->twice = g_step; r = 0; }
        else k->step = g_step;
    }
    if (FILE* f = script_log(); f && yes && q.op == 5) { std::fprintf(f, "%u\t%d\tequal\t%s%u\t%d\t%08X\t%08X\t%s\n", g_step, g_t60_tick ? 1 : 0, q.var > 0xFF ? "k" : "", q.var > 0xFF ? q.var - 0x100 : q.var, (int)q.value, q.who, q.from, r ? "" : "TWICE"); std::fflush(f); }
    return old ? yes : r;
}
T60_OUT void t60_holdv(uint32_t at, uint32_t object, uint32_t to) {
    struct K { uint32_t at, object, v[3]; };
    static K kept[32]; static uint32_t next = 0;
    K* k = std::find_if(kept, kept + 32, [&](const K& x) { return x.at == at && x.object == object; });
    if (g_t60_tick) {
        if (k == kept + 32) { k = &kept[next++ & 31]; k->at = at; k->object = object; }
        for (int i = 0; i < 3; ++i) k->v[i] = ld32(to + 4 * i);
    } else if (k != kept + 32) for (int i = 0; i < 3; ++i) st32(to + 4 * i, k->v[i]);
}
// A build made with T60_TALLY=1 (patch60.py): in which steps each slowed count runs, into tally.tsv: address, how often in all, in how many
// steps, in how many of them neither the step before nor the one after had it. Nearly all alone = it counts events (shots, presses), not time.
void t60_tally(uint32_t at) {
    if (g_t60_seen) { g_t60_seen(at); return; }                        // (true60/probe.cpp)
    struct T { uint32_t all = 0, steps = 0, alone = 0, last = 0, before = 0; };
    static T* const n = (T*)std::calloc(0x700000 / 4, sizeof(T));      // (a place a word of the game's code)
    static std::vector<uint32_t> met;
    static uint32_t told = 0;
    T& t = n[(at - 0x80000000u) >> 2 & 0x1BFFFF]; if (!t.all++) met.push_back(at);
    const uint32_t s = g_step + 2;                                    // (0: never)
    if (s < t.last) t.last = t.before = 0;                            // a quick load
    if (s != t.last) {
        ++t.steps;
        if (t.last && t.last - t.before > 1 && s - t.last > 1) ++t.alone;      // the last one had no neighbour
        t.before = t.last; t.last = s;
    }
    if (g_step < told) told = 0;
    if (g_step < told + 60) return;
    told = g_step;
    if (FILE* f = std::fopen("tally.tsv", "wb")) { for (uint32_t a : met) { const T& k = n[(a - 0x80000000u) >> 2 & 0x1BFFFF]; std::fprintf(f, "%08X\t%u\t%u\t%u\n", a, k.all, k.steps, k.alone); } std::fclose(f); }
}
T60_OUT void t60_draw() {
#ifdef _WIN32
    static const bool on = std::getenv("TLS_COST") != nullptr;
    if (!on) return;
    unsigned long long now = 0;
    QueryThreadCycleTime(GetCurrentThread(), &now);
    if (!draw_first) draw_first = now;
    draw_last = now;
#endif
}
// The main loop's calls one by one (patches.tsv, "mark"): the cycles from one mark to the next belong to the first; into parts.tsv.
T60_OUT void t60_mark(uint32_t at) {
#ifdef _WIN32
    static const bool on = std::getenv("TLS_COST") != nullptr;
    if (!on) return;
    static std::map<uint32_t, unsigned long long> sum;
    static uint32_t last = 0, from = 0;
    static unsigned long long was = 0;
    unsigned long long now = 0;
    QueryThreadCycleTime(GetCurrentThread(), &now);
    if (last && now > was) sum[last] += now - was;
    last = at; was = now;
    if (g_step < from) { sum.clear(); from = 0; }          // a quick load: anew
    if (g_step >= from + 60 && at < 0x80479B00u) {
        if (static FILE* f = std::fopen("parts.tsv", "wb"); f) {
            for (auto& [a, v] : sum) std::fprintf(f, "%u\t%u\t%08X\t%llu\n", from, g_step, a, v);
            std::fflush(f);
        }
        sum.clear(); from = g_step;
    }
#endif
}
#endif
