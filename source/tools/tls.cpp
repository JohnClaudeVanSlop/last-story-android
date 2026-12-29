// The Last Story — the port's own layer over the wiikit runtime.
//
// Linked into wiiboot by tls.cmake; the functions it replaces are listed in
// tls-hooks.txt, which the recompiler takes with --hooks. What belongs here
// is what only this game needs.
#include "slow.h"
#include "spots.h"
#include "rt.h"
#include "video.h"
#include "snap.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

namespace {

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
    spots_frame(in_event(c));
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
PPCFunc o_event_on, o_event_off, o_game_task, o_strap, o_strap_draw, o_calendar;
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
        rt_log("scene: %d,%d,%d,%d,%d,%d,%d,%d,%d", v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8]);
    }
    o_game_task(c);
}

// OSTicksToCalendarTime(ticks, out): the date in a save, and nothing else of the game's own. After a quick load the game's clock goes
// on from the quick save, so a save made then had that day's date, and "Continue" could stand on another slot than the newest.
// Only forwards: when the device's clock goes back (summer time ends), a save must not look older than the one before it.
// The clock itself stays as it is: play time and the game's timers count on it. Not in tests that compare two runs.
void calendar(PPCContext& c) {
    static const bool same = std::getenv("TLS_TRACE") || std::getenv("TLS_PRESS") || std::getenv("TLS_OLDDATE");
    const uint64_t t = (uint64_t)c.r[3] << 32 | c.r[4], now = ppc_timebase();
    const int64_t behind = os_date_behind(), second = 60750000;
    if (!same && !spots_running() && behind > 3 * second && now - t < 60ull * second) {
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
    snap_set_layer([](Snap& s) { s(read_done, read_result); if (s.in) spots_loaded(); });
    // A quick save remembers that the game has its save file: the game makes one, all zeros, as a new game begins, and later only
    // writes slots into it. Where there is none (only the quick saves were moved, or the file was removed), the next save would
    // be a lone slot, which the game calls corrupted. 17 slots of 79200 bytes and the heads.
    ios_snap_needs("/title/00010000/534c5350/data/savedata.dat", 1348992);
    spots_install();
    video_game_option = look_option;                   // the menu's switches for the picture's effects
    if (const char* e = std::getenv("LASTSTORY_LOOK"))  // "glow shadows": those that are not as the game has them
        for (std::string all = e; !all.empty();) {
            const size_t n = all.find(' ');
            if (const std::string one = all.substr(0, n); !one.empty()) look_option(one, "no");
            all = n == std::string::npos ? "" : all.substr(n + 1);
        }
    o_strap = ppc_hook("fn_805A6468", strap_step);
    o_strap_draw = ppc_hook("fn_805A6610", strap_draw);
    o_calendar = ppc_hook("fn_805F6090", calendar);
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
