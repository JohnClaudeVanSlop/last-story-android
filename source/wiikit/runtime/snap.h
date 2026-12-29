// wiikit runtime — snapshots of the running game (snap.cpp).
//
// A snapshot holds the console, not the program: guest memory, the devices'
// registers, and for each guest thread its registers and where it goes on.
// Recompiled code keeps every register in PPCContext and every return address
// on the guest's stack, so a thread parked in a call is entered again after
// that call (resume.cpp, generated) and returns up its own guest stack. So
// one build's snapshots load in another.
//
// They are taken where the game's layer says a frame has ended (snap_point),
// once every other guest thread is parked in the scheduler outside any
// interrupt, no IOS request is under way and each call on every guest stack
// can be entered again.
#pragma once
#include "rt.h"
#include <functional>
#include <cstring>
#include <type_traits>
#include <vector>

// One device's state, written or read by the same function: s(x) for each value, in a fixed order. What a later
// version adds goes at the end: read from an older snapshot it keeps the value it has.
struct Snap {
    std::vector<uint8_t> b;
    size_t at = 0;
    bool in = false;                                   // reading
    void raw(void* p, size_t n) {
        if (!in) b.insert(b.end(), (const uint8_t*)p, (const uint8_t*)p + n);
        else if (at + n <= b.size()) { std::memcpy(p, b.data() + at, n); at += n; }
        else at = b.size() + 1;                        // (nothing more is read)
    }
    bool more() const { return !in || at < b.size(); }
    template <class T> void operator()(T& v) { static_assert(std::is_trivially_copyable_v<T>); raw(&v, sizeof v); }
    template <class A, class B, class... R> void operator()(A& a, B& b2, R&... r) { (*this)(a); (*this)(b2, r...); }
    template <class C> void list(C& v) {               // a container of plain values
        uint32_t n = (uint32_t)v.size();
        (*this)(n);
        if (in) { if (n > (64u << 20) || !more()) n = 0; v.resize(n); }
        for (auto& x : v) (*this)(x);
    }
    void bytes(std::vector<uint8_t>& v) {
        uint32_t n = (uint32_t)v.size();
        (*this)(n);
        if (in) { if (at + n > b.size()) n = 0; v.resize(n); }
        raw(v.data(), n);
    }
    void text(std::string& t) {
        std::vector<uint8_t> v(t.begin(), t.end());
        bytes(v);
        if (in) t.assign(v.begin(), v.end());
    }
    void time(GameClock::time_point& t) {              // as the distance from now, which stands still meanwhile
        const auto now = GameClock::now();
        int64_t d = t == GameClock::time_point{} ? INT64_MIN : (int64_t)(t - now).count();
        (*this)(d);
        if (in) t = d == INT64_MIN ? GameClock::time_point{} : now + GameClock::duration(d);
    }
};

// ---- asked for, from any thread --------------------------------------------------------------
// kind: "save" or "load"; path; ok; what went wrong, for the player
using SnapTold = void (*)(const std::string& kind, const std::string& path, bool ok, const std::string& why);
void snap_set_told(SnapTold told);
// Both are done at the next moment that allows it; told is called when it is done, or when none came within some seconds.
// info: a few words kept in the file (place, build), read back by snap_info. False: another is under way.
bool snap_save(const std::string& path, const std::string& info);
// One for the port itself: only `told` hears of it, the file is packed at low priority, and it gives way to the player's.
bool snap_save_aside(const std::string& path, const std::string& info, void (*told)(bool ok, const std::string& why));
void snap_aside_drop();                            // not wanted any more, if it has not been taken yet
// before: the present state is kept there first (empty: not kept). It loads only if that went well, or if there is no game to keep yet.
bool snap_load(const std::string& path, const std::string& before, const std::string& info);
// The port's own load: `first` is called right before the other state is put in place (the game stands still, the devices are locked), and
// only then; it may be done in a cutscene, too, if nothing is to be kept.
bool snap_load_with(const std::string& path, const std::string& before, const std::string& info, std::function<void()> first);
std::string snap_info(const std::string& path);        // empty: no snapshot, or not one this program can read

// ---- the game's layer ------------------------------------------------------------------------
// A frame has ended and the hooked function that calls this has nothing left to do: the guest goes on at c.lr. May not
// return (another state was loaded). refuse: why this is no moment for it (a cutscene), or null.
void snap_point(PPCContext& c, const char* refuse);
void snap_set_layer(void (*layer)(Snap&));             // its own state, if it keeps any

// ---- the devices' (each in its own file) -----------------------------------------------------
bool os_snap_ready(PPCContext& c, std::string& why);   // the other guest threads can be taken up again as they are
void os_snap_missing(PPCContext& c, std::vector<uint32_t>& all);
void os_snap(Snap& s, PPCContext& c);
bool os_snap_fits(Snap& s, uint32_t (*word)(const void* image, uint32_t addr), const void* image, std::string& why);
bool os_snap_hold(bool on);                            // the game's time stands still; false: it is paused already
void os_snap_end_threads();                            // every other host thread that carries a guest thread ends
[[noreturn]] void os_snap_leave();                     // so does this one; those of the state just read go on
bool ios_snap_ready(std::string& why);
void ios_snap(Snap& s);
void hw_snap(Snap& s);
bool gx_snap_ready(std::string& why);
struct SnapCopy { uint32_t addr; std::vector<uint8_t> bytes; };
// EFB copies that are only on the host's GPU, as RAM would hold them. Asked for: the function given back waits for them (on
// any thread but the renderer's) and hands them over, as they were at this moment.
void gx_snap_copies(std::vector<SnapCopy>& out);
std::function<void(std::vector<SnapCopy>&)> gx_snap_ask(bool game = false);     // game: it waits on a thread of the game's
void gx_snap(Snap& s);
void gx_dff(const std::string& ask);                   // a frame for Dolphin's FIFO player
void wpad_snap(Snap& s);
void ax_snap(Snap& s);

void (*ppc_resume_at(uint32_t pc))(PPCContext&, uint32_t);   // null: cannot be entered there