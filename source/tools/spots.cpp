// The Last Story — test spots.
//
// A press belongs to a frame of the game since the snapshot was loaded, and to a reading of the controller within that
// frame, not to a time on the clock. So a replay gives the game the same presses at the same steps, however fast it runs
// (TEST_SPOTS.md: the same for a minute of play, up to a loading screen).
//
// A spot's recording: presses.txt (frame, reading, buttons, sticks, triggers: one line at each change), steps.txt (frame,
// readings, seconds, draws, vertices, state lists, cutscene), record.txt (the recorder's lines: slow.h), small pictures.
//
// For tests:
//   TLS_PRESS=record:FILE    the presses from the next snapshot loaded on
//   TLS_PRESS=replay:FILE    the presses come from the file; the real controller is not looked at
//   TLS_TRACE=FILE           the steps, for comparing two runs
//   TLS_SLOWSTEP=300,600,40  from step 300 to 600 each takes 40 ms more: does a replay stay the same where the game is slow?
//   TLS_MEMAT=30,300,900     at these frames the game's memory goes to TRACE.N.bin
//   TLS_SPOT=AT|STATE|OWN|NAND|DIR|PLAY|HOME   a whole spot without an app: at second AT; HOME: the player's save folder
#include "spots.h"
#include "rt.h"
#include "slow.h"
#include "snap.h"
#include "video.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

struct Press { uint32_t frame, nth, buttons; float s[6]; };
struct Step { uint32_t frame, nth, draws, vertices, lists; float t; bool scene; };
void line(std::string& to, const Press& p) {
    char b[160];
    std::snprintf(b, sizeof b, "%u %u %X %.9g %.9g %.9g %.9g %.9g %.9g\n", p.frame, p.nth, p.buttons, p.s[0], p.s[1], p.s[2], p.s[3], p.s[4], p.s[5]);
    to += b;
}
void line(std::string& to, const Step& s) {
    char b[120];
    std::snprintf(b, sizeof b, "%u %u %.4f %u %u %u %d\n", s.frame, s.nth, s.t, s.draws, s.vertices, s.lists, s.scene ? 1 : 0);
    to += b;
}

// ---- the count, from the last snapshot loaded on (all on the game's thread) -------------------------
bool begun = false;
uint32_t frame = 0, nth = 0;
uint64_t tb0 = 0, work0[8] = {};
Press now{}, given{};                  // the last one kept; the last one played again

// ---- a test's settings
bool recording = false, replaying = false;
FILE *press_file = nullptr, *trace = nullptr;
std::string trace_name;
std::vector<Press> kept;
size_t at = 0;                         // the next of them
std::vector<uint32_t> memory_at;

// ---- a spot -----------------------------------------------------------------------------------------
enum Phase { NONE, ASKED, LOADING, COUNT, PLAY, OVER };     // ASKED: nothing has changed for the player yet
std::atomic<Phase> phase{NONE};
std::atomic<bool> stop{false}, go{false};               // go: the countdown is over
SpotPort port{};
SpotAsk ask;
struct Taken {
    std::vector<Press> presses;
    std::vector<Step> steps;
    double played = 0, scenes = 0, from = 0, second = 0, worst = 30;     // seconds; when play began; this second's begin
    int heavy = 0, in_second = 0, pictures = 0;
    bool counts = true;                                // this second: only play, from its begin to its end
    uint64_t mark = 0;
    std::string place;
};
std::unique_ptr<Taken> run;                            // (the game's thread, until it is over)

double seconds() { return (double)(os_tb_now() - tb0) / (double)tb_hz(); }

void controller(int chan, ClassicState& k) {
    if (!chan && spots_test_pad) spots_test_pad(k);
    if (chan || !begun) return;
    const uint32_t n = nth++;
    if (replaying) {
        while (at < kept.size() && (kept[at].frame < frame || (kept[at].frame == frame && kept[at].nth <= n))) given = kept[at++];
        k.buttons = given.buttons;
        k.lx = given.s[0]; k.ly = given.s[1]; k.rx = given.s[2]; k.ry = given.s[3]; k.lt = given.s[4]; k.rt = given.s[5];
    }
    if (!press_file && !run) return;
    Press p{frame, n, k.buttons, {k.lx, k.ly, k.rx, k.ry, k.lt, k.rt}};
    if (p.buttons == now.buttons && !std::memcmp(p.s, now.s, sizeof p.s)) return;
    now = p;
    if (run) run->presses.push_back(p);
    if (press_file) { std::string l; line(l, p); std::fputs(l.c_str(), press_file); std::fflush(press_file); }
}

bool write(const std::string& path, const std::string& s) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    const bool ok = std::fwrite(s.data(), 1, s.size(), f) == s.size();
    return !std::fclose(f) && ok;
}
void over(const char* why) {
    phase = OVER;
    rt_log("spots: over, %s: step %u, %.1f s of play, %d slow seconds", why, frame, run->played, run->heavy);
    std::thread([r = std::shared_ptr<Taken>(std::move(run)), dir = ask.dir, why = std::string(why), steps = frame] {
        std::string p, s;
        for (const Press& x : r->presses) line(p, x);
        for (const Step& x : r->steps) line(s, x);
        const bool ok = write(dir + "/presses.txt", p) & write(dir + "/steps.txt", s) & write(dir + "/record.txt", slow_since(r->mark));
        char b[400];
        std::snprintf(b, sizeof b, "ended: %s\nplace-key: %s\nsteps: %u\nplayed: %.1f\ncutscenes: %.1f\nunder-29: %d\nworst: %.1f\nwritten: %s\n",
                      why.c_str(), r->place.c_str(), steps, r->played, r->scenes, r->heavy, r->worst, ok ? "yes" : "no");
        if (port.ended) port.ended(dir, b);
    }).detach();
}
// one step of a spot; the frame's own numbers are in s
void spot_step(const Step& s) {
    if (phase == LOADING) phase = COUNT;
    if (phase == COUNT && !frame) return;
    if (phase == COUNT && !go) {                       // its first picture is on the screen: it stands still there, and again
        os_pause(true);                                // if closing the menu or coming back to the app let it go on
        if (frame == 1) { if (port.count) std::thread(port.count).detach(); else spots_go(); }
        return;
    }
    if (phase == COUNT) {
        phase = PLAY;
        run->from = run->second = s.t;
        run->place = video_place();
    }
    if (phase != PLAY) return;
    run->steps.push_back(s);
    if (s.scene) run->counts = false;
    ++run->in_second;
    if (const double d = s.t - run->second; d >= 1) {
        const double fps = run->in_second / d;
        if (!run->counts) run->scenes += d;
        else if (d < 5) {                              // (longer: it stood still, and not by its own fault)
            run->played += d;
            if (fps < 29) ++run->heavy;
            run->worst = std::min(run->worst, fps);
        }
        run->second = s.t;
        run->in_second = 0;
        run->counts = !s.scene;
    }
    const double t = s.t - run->from;
    if (run->pictures < 4 && t > 2 + 18 * run->pictures) {
        const std::string d = ask.dir + "/pictures-" + std::to_string(++run->pictures);
        std::error_code ec;
        std::filesystem::create_directories(d, ec);
        video_picture(d);
    }
    if (stop) over("stopped by the player");
    else if (run->played >= ask.play && run->heavy >= ask.heavy) over("enough");
    else if (t >= ask.most) over("the longest time");
}

// the time stands still while it is copied, so that this is no late frame to the game
void keep_memory() {
    os_pause(true);
    auto b = std::make_shared<std::vector<uint8_t>>(0x05800000u);
    std::memcpy(b->data(), host(0x80000000u), 0x01800000u);
    std::memcpy(b->data() + 0x01800000u, host(0x90000000u), 0x04000000u);
    os_pause(false);
    std::thread([b, name = trace_name + "." + std::to_string(frame) + ".bin"] {
        if (FILE* f = std::fopen(name.c_str(), "wb")) { std::fwrite(b->data(), 1, b->size(), f); std::fclose(f); }
    }).detach();
}

// TLS_SPOT: what the app does, without one
std::string test_own, test_home;
void test_spot(const char* s) {
    std::vector<std::string> v(1);
    for (; *s; ++s) if (*s == '|') v.emplace_back(); else v.back() += *s;
    if (v.size() != 7) { rt_log("spots: TLS_SPOT needs seven parts"); return; }
    slow_set_port({});                                 // the lines are kept (WIIKIT_SLOW), and no recording of its own
    test_own = v[2];
    test_home = v[6];
    spots_set_port({[] { std::this_thread::sleep_for(std::chrono::seconds(3)); spots_go(); },
                    [](const std::string& dir, const std::string& facts) { write(dir + "/info.txt", facts); spots_back(test_own, test_home); }});
    std::thread([v] {
        std::this_thread::sleep_for(std::chrono::duration<double>(std::atof(v[0].c_str())));
        SpotAsk a;
        a.state = v[1]; a.own = v[2]; a.nand = v[3]; a.dir = v[4]; a.info = "test"; a.play = std::atof(v[5].c_str());
        if (!spots_start(a)) rt_log("spots: not begun");
    }).detach();
}

}  // namespace

void spots_set_port(const SpotPort& p) { port = p; }
bool spots_running() { return phase != NONE; }
bool spots_start(const SpotAsk& a) {
    Phase none = NONE;
    if (!phase.compare_exchange_strong(none, ASKED)) return false;
    ask = a;
    stop = go = false;
    // `first` runs only once the player's moment is written whole: until then nothing has changed for them
    if (snap_load_with(a.state, a.own, a.info, [] {
            ios_set_nand(ask.nand);
            slow_by_hand(true);
            run = std::make_unique<Taken>();
            run->mark = slow_mark();
            phase = LOADING;
        })) return true;
    phase = NONE;
    return false;
}
void spots_failed() { Phase a = ASKED; phase.compare_exchange_strong(a, NONE); }
void spots_go() { if (phase == COUNT) { go = true; os_pause(false); } }
void spots_stop() { stop = true; }
bool spots_back(const std::string& own, const std::string& nand) {
    return snap_load_with(own, "", "", [nand] {
        ios_set_nand(nand);
        slow_by_hand(false);
        run.reset();
        phase = NONE;
    });
}

void spots_loaded() {
    if (!recording && !replaying && !trace && !run) { begun = false; return; }
    begun = true;
    frame = nth = 0;
    at = 0;
    now = given = Press{};
    tb0 = os_tb_now();
    gx_work(work0);
    rt_log("spots: begun, %s", run ? "a spot" : recording ? "recording" : replaying ? "replaying" : "watching");
}

void (*spots_test_pad)(ClassicState&) = nullptr;
void (*spots_test_step)(bool) = nullptr;
void spots_frame(bool cutscene) {
    if (spots_test_step) spots_test_step(cutscene);
    if (!begun) return;
    uint64_t w[8];
    gx_work(w);
    const Step s{frame, nth, (uint32_t)(w[0] - work0[0]), (uint32_t)(w[1] - work0[1]), (uint32_t)(w[2] - work0[2]), (float)seconds(), cutscene};
    if (trace) {
        std::string l;
        line(l, s);
        std::fputs(l.c_str(), trace);
        if (frame % 30 == 0) std::fflush(trace);
    }
    std::memcpy(work0, w, sizeof w);
    if (run) spot_step(s);
    for (uint32_t m : memory_at) if (m == frame) keep_memory();
    if (replaying && at == kept.size() && at) { at = 0; kept.clear(); rt_log("spots: the last press was given, frame %u", frame); }
    ++frame;
    nth = 0;
    static const char* slowly = std::getenv("TLS_SLOWSTEP");
    static unsigned from = 0, to = 0, more = 0;
    static const bool slow = slowly && std::sscanf(slowly, "%u,%u,%u", &from, &to, &more) == 3;
    if (slow && frame >= from && frame < to) std::this_thread::sleep_for(std::chrono::milliseconds(more));
}

void spots_install() {
    wpad_set_classic_filter(controller);
    if (const char* p = std::getenv("TLS_PRESS")) {
        if (!std::strncmp(p, "record:", 7)) {
            press_file = std::fopen(p + 7, "wb");
            recording = press_file != nullptr;
        } else if (!std::strncmp(p, "replay:", 7)) {
            if (FILE* f = std::fopen(p + 7, "rb")) {
                Press k;
                while (std::fscanf(f, "%u %u %X %f %f %f %f %f %f", &k.frame, &k.nth, &k.buttons, &k.s[0], &k.s[1], &k.s[2], &k.s[3], &k.s[4], &k.s[5]) == 9) kept.push_back(k);
                std::fclose(f);
                replaying = true;
            }
            rt_log("spots: %zu changes to play again", kept.size());
        }
    }
    if (const char* t = std::getenv("TLS_TRACE")) { trace_name = t; trace = std::fopen(t, "wb"); }
    if (const char* m = std::getenv("TLS_MEMAT"))
        for (char* e; *m; m = *e == ',' ? e + 1 : e) { const unsigned long v = std::strtoul(m, &e, 10); if (e == m) break; memory_at.push_back((uint32_t)v); }
    if (const char* s = std::getenv("TLS_SPOT")) test_spot(s);
}
