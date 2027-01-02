// wiikit runtime — the slowdown recorder (slow.h).
#include "slow.h"
#include "rt.h"
#include "snap.h"
#include "video.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <mutex>
#include <set>
#include <thread>
#include <vector>
#ifndef _WIN32
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

std::atomic<bool> g_slow_on{false};
std::atomic<uint64_t> g_disc_bytes{0};

namespace {
using Clock = std::chrono::steady_clock;
const Clock::time_point t0 = Clock::now();
double now_s() { return std::chrono::duration<double>(Clock::now() - t0).count(); }

// ---- the limits ------------------------------------------------------------------------------------
constexpr double BEFORE = 15, CALM = 10, MOST = 120;   // seconds: kept from before, after the last dip, of one recording
constexpr double LOW = 29.0 / 30, BAD = 24, JUMP = 100;   // of the game's pace (slow_rate): 29 at 30, 58 at 60; frames a second; one frame's ms
constexpr double LOADS = 3;                            // MB a second read from the disc: the game loads

// ---- the ring --------------------------------------------------------------------------------------
struct Head { char magic[8]; uint32_t state, none; uint64_t written, size; int64_t epoch; };
constexpr size_t RING = 1u << 20, AT = 64;
std::mutex ring_mx;
uint8_t* ring = nullptr;                               // the header, then RING bytes
Head* head() { return reinterpret_cast<Head*>(ring); }

bool ring_open(const std::string& folder) {
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
#ifndef _WIN32
    const std::string path = folder + "/ring.bin";
    const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (fd >= 0) {
        // written, not only made longer: a hole that cannot be filled later would end the program
        std::vector<uint8_t> none(AT + RING);
        void* p = MAP_FAILED;
        if (::write(fd, none.data(), none.size()) == (ssize_t)none.size()) p = mmap(nullptr, none.size(), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        ::close(fd);
        if (p != MAP_FAILED) ring = static_cast<uint8_t*>(p);
    }
#endif
    if (!ring) ring = static_cast<uint8_t*>(std::calloc(1, AT + RING));   // then a crash leaves nothing behind
    if (!ring) return false;
    Head h{{'W', 'K', 'R', 'I', 'N', 'G', '1', 0}, 1, 0, 0, RING, 0};
    h.epoch = (int64_t)std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count() - (int64_t)now_s();
    std::memcpy(ring, &h, sizeof h);
    return true;
}
void ring_put(const char* p, size_t n) {               // (under ring_mx)
    const uint64_t w = head()->written;
    const size_t at = (size_t)(w % RING), first = std::min(n, RING - at);
    std::memcpy(ring + AT + at, p, first);
    std::memcpy(ring + AT, p + first, n - first);
    head()->written = w + n;
}
std::string ring_from(uint64_t from) {                 // whole lines from there on
    std::lock_guard<std::mutex> lk(ring_mx);
    if (!ring) return {};
    const uint64_t w = head()->written;
    bool cut = from > 0;
    if (w - from > RING) { from = w - RING; cut = true; }
    std::string s((size_t)(w - from), '\0');
    const size_t at = (size_t)(from % RING), first = std::min(s.size(), RING - at);
    std::memcpy(s.data(), ring + AT + at, first);
    std::memcpy(s.data() + first, ring + AT, s.size() - first);
    if (cut) { const size_t e = s.find('\n'); s.erase(0, e == std::string::npos ? s.size() : e + 1); }
    return s;
}

// ---- what is known --------------------------------------------------------------------------------
SlowPort port{};
std::mutex mx;                                         // all of the following
struct Mark { double t; uint64_t at; };
std::deque<Mark> marks;                                // where in the ring each second began
double quiet_until = 5, load_t = 0;
bool loading = false, calm_first = false;
std::atomic<bool> closing{false};
int held = 0, busy = 0;                                // seconds the port itself held the game in; recordings not finished yet
double rate = 30;                                      // the game's pace now
std::set<std::string> moments;                         // places that gave a start moment for a small dip in this run: no second one, it costs the game some frames
double fps_was = 30;                                   // a frame counted a moment late makes 28.7 and then 31.8: both seconds must be low
int still = 0, very = 0, calm = 0;
uint64_t disc_was = 0;
struct Second { double fps; bool low; };
std::array<Second, 5> last{};
size_t last_n = 0;
struct Event {
    bool on = false;
    double begun = 0, dip = 0, worst = 99, jump = 0, missing = 0;
    int lows = 0;
    std::string why, place, scene;
} ev;

struct Job { char kind; std::string text; double begun = 0; };   // 'b' begin, 'f' begin, without a snapshot (frozen, or a small dip where there is one), 'e' end, '!' very slow
std::deque<Job> jobs;
struct Pixels { int slot, w, h; std::vector<uint8_t> px; };
std::deque<Pixels> pixels;
std::condition_variable cv;

// pictures: 0..29 two a second, always; 30..39 at these seconds of a recording
constexpr int ROUND = 30;
constexpr double LATER[SLOW_PICTURES - ROUND] = {3.5, 6, 9, 14, 20, 28, 38, 55, 80, 110};
double pic_at[SLOW_PICTURES];
double pic_last = 0;
int pic_round = 0, pic_later = 0, pic_turn = 0;
bool pic_due = false, pic_reading = false;             // a recording is over: which ones is known soon; they are being read
int pic_out = 0;                                       // asked for, not here yet
double pic_from = 0;
std::vector<int> pic_left;

void finish(const char* why) {                         // (under mx)
    if (!ev.on) return;
    ev.on = false;
    ++busy;
    pic_due = true;
    const double t = now_s();
    char b[512];
    std::snprintf(b, sizeof b, "why: %s\nended: %s\nplace-key: %s\ncutscene: %s\nseconds: %.0f\nrate: %.0f\nunder-29: %d\nworst: %.1f\nlongest-frame: %.0f\nmissing: %.0f\nbegun-at: %.3f\nended-at: %.3f\n",
                  ev.why.c_str(), why, ev.place.c_str(), ev.scene.c_str(), t - ev.begun, rate, ev.lows, ev.worst > 90 ? rate : ev.worst, ev.jump, ev.missing, ev.begun, t);
    jobs.push_back({'e', b, ev.begun});
    cv.notify_all();
}
void begin(const std::string& why, char kind) {        // (under mx)
    ev = Event{};
    ev.on = true;
    ev.begun = ev.dip = now_s();
    ev.why = why;
    ev.place = video_place();
    const std::string s = video_stats();
    ev.scene = !s.empty() && s.back() == '1' ? "yes" : "no";
    pic_later = 0;
    for (int i = ROUND; i < SLOW_PICTURES; ++i) pic_at[i] = -1;
    jobs.push_back({kind, why, ev.begun});
    cv.notify_all();
}
void forget() { last.fill({rate, false}); very = 0; fps_was = rate; }    // (under mx)

// ---- the device's own figures, as far as an app may read them -------------------------------------
struct Gauge { std::string name; int fd; double by; };
std::vector<Gauge> gauges;
#ifndef _WIN32
long gauge(int fd) {
    char b[32];
    const ssize_t n = ::pread(fd, b, sizeof b - 1, 0);
    if (n <= 0) return -1;
    b[n] = 0;
    return std::atol(b);
}
void gauges_open() {
    auto add = [](const std::string& name, const std::string& path, double by) {
        const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) return false;
        if (gauge(fd) < 0) { ::close(fd); return false; }
        gauges.push_back({name, fd, by});
        return true;
    };
    std::string can, not_;
    auto tell = [&](const char* what, bool ok) { (ok ? can : not_) += std::string(" ") + what; };
    bool cpu = false, heat = false;
    for (int i = 0; i < 16; ++i) cpu |= add("cpu" + std::to_string(i) + " MHz", "/sys/devices/system/cpu/cpufreq/policy" + std::to_string(i) + "/scaling_cur_freq", 1e3);
    tell("processor-clocks", cpu);
    cpu = false;                                       // what a power mode, heat or an app lets them run at
    for (int i = 0; i < 16; ++i) cpu |= add("cpu" + std::to_string(i) + " top MHz", "/sys/devices/system/cpu/cpufreq/policy" + std::to_string(i) + "/scaling_max_freq", 1e3);
    tell("processor-top-clocks", cpu);
    tell("chip-clock", add("chip MHz", "/sys/class/kgsl/kgsl-3d0/gpuclk", 1e6) || add("chip MHz", "/sys/class/kgsl/kgsl-3d0/devfreq/cur_freq", 1e6));
    tell("chip-top-clock", add("chip top MHz", "/sys/class/kgsl/kgsl-3d0/max_gpuclk", 1e6) || add("chip top MHz", "/sys/class/kgsl/kgsl-3d0/devfreq/max_freq", 1e6));
    tell("chip-busy", add("chip busy %", "/sys/class/kgsl/kgsl-3d0/gpu_busy_percentage", 1));
    int cpus = 0, chips = 0;
    for (int i = 0; i < 120 && (cpus < 3 || chips < 1); ++i) {
        const std::string z = "/sys/class/thermal/thermal_zone" + std::to_string(i);
        FILE* f = std::fopen((z + "/type").c_str(), "r");
        if (!f) continue;
        char type[64] = "";
        if (!std::fgets(type, sizeof type, f)) type[0] = 0;
        std::fclose(f);
        type[std::strcspn(type, "\n")] = 0;
        if (!std::strncmp(type, "cpu-", 4) && cpus < 3) cpus += add(std::string(type) + " C", z + "/temp", 1e3);
        if (!std::strncmp(type, "gpuss", 5) && chips < 1) chips += add(std::string(type) + " C", z + "/temp", 1e3);
        heat |= cpus + chips > 0;
    }
    tell("temperatures", heat);
    rt_log("slow: the app may read:%s; not:%s", can.empty() ? " nothing" : can.c_str(), not_.empty() ? " -" : not_.c_str());
}
void gauges_read() {
    if (gauges.empty()) return;
    std::string s = "device:";
    char b[64];
    for (const Gauge& g : gauges) {
        std::snprintf(b, sizeof b, " %s %.0f;", g.name.c_str(), (double)gauge(g.fd) / g.by);
        s += b;
    }
    slow_note(s);
}
#else
void gauges_open() {}
void gauges_read() {}
#endif

// ---- the recorder's thread: folders, files ---------------------------------------------------------
std::atomic<int> snap_state{0};                        // 1 asked for, 2 kept, 3 not
std::string snap_why;                                  // (written before 3)
void snap_told(bool ok, const std::string& why) {
    if (!ok) snap_why = why;
    snap_state = ok ? 2 : 3;
    cv.notify_all();
}

std::string dir;                                       // of the recording under way
void do_begin(const Job& j) {
    snap_state = 0;
    dir = port.begin ? port.begin(j.text) : "";
    if (dir.empty()) { rt_log("slow: %s, but there is no room for a recording", j.text.c_str()); return; }
    rt_log("slow: recording: %s", j.text.c_str());
    if (j.kind == 'f') return;
    snap_state = 1;
    if (!snap_save_aside(dir + "/state.snap", "slow place", snap_told)) snap_told(false, "another save was under way");
}
void recorded(const Job& j) {
    if (dir.empty()) { std::lock_guard<std::mutex> lk(mx); pic_due = false; return; }
    uint64_t from = 0;
    {
        std::lock_guard<std::mutex> lk(mx);
        for (const Mark& m : marks) if (m.t <= j.begun - BEFORE || &m == &marks.front()) from = m.at;
        pic_from = j.begun - BEFORE - 1;
        pic_left.clear();
        for (int i = 0; i < SLOW_PICTURES; ++i) if (pic_at[i] >= pic_from) pic_left.push_back(i);
        std::sort(pic_left.begin(), pic_left.end(), [](int a, int b) { return pic_at[a] > pic_at[b]; });      // read from the back
        pixels.clear();
        pic_out = 0;
        pic_due = false;
        pic_reading = !pic_left.empty();
    }
    const std::string text = ring_from(from);
    bool ok = false;
    if (FILE* f = std::fopen((dir + "/record.txt").c_str(), "wb")) {
        ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
        ok = !std::fclose(f) && ok;
    }
    int pictures = 0;
    const double until = now_s() + 15;
    for (;;) {
        Pixels p{};
        {
            std::unique_lock<std::mutex> lk(mx);
            cv.wait_for(lk, std::chrono::milliseconds(200), [] { return !pixels.empty() || !pic_reading; });
            if (pixels.empty()) {
                if (!pic_reading) break;
                if (now_s() > until) { pic_left.clear(); pic_reading = false; break; }      // the renderer stands still
                continue;
            }
            p = std::move(pixels.front());
            pixels.pop_front();
        }
        char name[64];
        std::snprintf(name, sizeof name, "/%02d_%+.1fs", pictures + 1, pic_at[p.slot] - j.begun);
        if (video_write_picture(dir + name, p.w, p.h, p.px.data())) ++pictures;
    }
    for (int i = 0; i < 60 && snap_state == 1 && !closing; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(200));
    if (snap_state == 1) { snap_aside_drop(); snap_told(false, "there was no time for it"); }
    const std::string facts = j.text + "pictures: " + std::to_string(pictures) + "\nstart-moment: " +
                              (snap_state == 2 ? "yes" : snap_state == 3 ? "no, " + snap_why : "no") + (ok ? "\n" : "\nrecord: not written\n");
    if (port.end) port.end(dir, facts);
    rt_log("slow: recorded, %zu bytes of lines, %d pictures, start moment: %s", text.size(), pictures, snap_state == 2 ? "yes" : "no");
    dir.clear();
}
void do_end(const Job& j) {
    recorded(j);
    std::lock_guard<std::mutex> lk(mx);
    --busy;
}
void worker() {
#ifndef _WIN32
    setpriority(PRIO_PROCESS, (id_t)gettid(), 10);
#endif
    gauges_open();
    double next = now_s();
    for (;;) {
        Job j{};
        {
            std::unique_lock<std::mutex> lk(mx);
            cv.wait_for(lk, std::chrono::duration<double>(std::max(0.05, next - now_s())), [] { return !jobs.empty(); });
            if (!jobs.empty()) { j = std::move(jobs.front()); jobs.pop_front(); }
        }
        if (j.kind == 'b' || j.kind == 'f') do_begin(j);
        else if (j.kind == 'e') do_end(j);
        else if (j.kind == '!' && port.bad) port.bad();
        if (now_s() >= next) {
            next = now_s() + 1;
            if (g_slow_on && !os_paused()) gauges_read();
        }
    }
}

// WIIKIT_SLOWTEST="50:45x12 90:150x0 100:crash 100:freeze": from second 50 on each frame takes 45 ms more, for 12 s; one
// frame 150 ms; the program crashes, or stands still
void test(double t) {
    struct Do { double at, ms, len; char what; bool done; };
    static std::vector<Do> all = [] {
        std::vector<Do> v;
        const char* s = std::getenv("WIIKIT_SLOWTEST");
        for (int n = 0; s && *s; s += n) {
            Do d{0, 0, 0, 0, false};
            char word[16];
            if (std::sscanf(s, " %lf:%lfx%lf%n", &d.at, &d.ms, &d.len, &n) == 3) d.what = 's';
            else if (std::sscanf(s, " %lf:%15[a-z]%n", &d.at, word, &n) == 2) d.what = word[0];
            else break;
            v.push_back(d);
        }
        return v;
    }();
    for (Do& d : all) {
        if (d.done || t < d.at) continue;
        if (d.what == 'c') { rt_log("slow: a test ends the game here"); std::fflush(stderr); std::abort(); }
        if (d.what == 'f') { rt_log("slow: a test holds the game here"); for (;;) std::this_thread::sleep_for(std::chrono::seconds(1)); }
        if (d.len > 0 && t >= d.at + d.len) { d.done = true; continue; }
        std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(d.ms));
        if (d.len <= 0) d.done = true;
    }
}
double frame_t = 0, longest = 0;                       // (the renderer's thread; frame_t 0: the next one says nothing)
std::atomic<bool> frame_new{false};
}  // namespace

static bool by_hand = false, wanted = true;            // (under mx)
void slow_set_port(const SlowPort& p) {
    port = p;
    const char* folder = std::getenv("WIIKIT_SLOW");
    if (!folder || !*folder || ring) return;
    if (!ring_open(folder)) return;
    for (double& a : pic_at) a = -1;
    forget();
    g_slow_on = wanted = !std::getenv("WIIKIT_SLOWOFF");
    rt_tap = slow_line;
    std::thread(worker).detach();
}

void slow_by_hand(bool on) {
    if (!ring) return;
    std::lock_guard<std::mutex> lk(mx);
    if (on == by_hand) return;
    finish("by hand");
    if (on) wanted = g_slow_on;
    by_hand = on;
    g_slow_on = on || wanted;
    frame_new = true;
    quiet_until = std::max(quiet_until, now_s() + 3);
    forget();
}
uint64_t slow_mark() { std::lock_guard<std::mutex> lk(ring_mx); return ring ? head()->written : 0; }
std::string slow_since(uint64_t mark) { return ring_from(mark); }
void slow_enable(bool on) {
    if (!ring) return;
    { std::lock_guard<std::mutex> lk(mx); if (by_hand) { wanted = on; return; } }
    std::lock_guard<std::mutex> lk(mx);
    if (!on) finish("switched off");
    else if (!g_slow_on) { frame_new = true; quiet_until = std::max(quiet_until, now_s() + 1); }     // the time it was off is no long frame
    g_slow_on = on;
    forget();
}

void slow_line(const char* s, size_t n) {
    if (!g_slow_on.load(std::memory_order_relaxed)) return;
    char t[24];
    const int k = std::snprintf(t, sizeof t, "%.3f ", now_s());
    n = std::min<size_t>(n, 2000);
    std::lock_guard<std::mutex> lk(ring_mx);
    ring_put(t, (size_t)k);
    ring_put(s, n);
    ring_put("\n", 1);
}
void slow_note(const std::string& s) { slow_line(s.data(), s.size()); }

void slow_break(const char* why, double seconds) {
    if (!ring) return;
    std::lock_guard<std::mutex> lk(mx);
    finish(why);
    quiet_until = std::max(quiet_until, now_s() + seconds);
    calm_first = false;
    frame_new = true;
    forget();
}
void slow_rate(double now) {
    std::lock_guard<std::mutex> lk(mx);
    if (now == rate) return;
    if (ring) finish("another pace");                  // (with the old one in its facts)
    rate = now;
    quiet_until = std::max(quiet_until, now_s() + 2);
    frame_new = true;
    forget();
}
void slow_place() {
    if (!ring) return;
    slow_break("another place", 2);
    std::lock_guard<std::mutex> lk(mx);
    loading = true;
    still = 0;
    load_t = now_s();
}
void slow_own() { std::lock_guard<std::mutex> lk(mx); held = 2; }
void slow_freeze() {
    if (!g_slow_on) return;
    std::lock_guard<std::mutex> lk(mx);
    if (!ev.on) begin("the game stood still", 'f');
    else ev.why += ", then the game stood still";
    finish("the game stood still");
}
void slow_closing() {
    if (!ring) return;
    std::lock_guard<std::mutex> lk(mx);
    finish("the game was closed");
}
void slow_closed() {
    if (!ring) return;
    const double until = now_s() + 4;
    for (;; std::this_thread::sleep_for(std::chrono::milliseconds(20))) {
        std::lock_guard<std::mutex> lk(mx);
        closing = now_s() > until - 2;                 // (a start moment still being packed gets two seconds)
        if (!busy || now_s() > until) break;
    }
    std::lock_guard<std::mutex> lk(ring_mx);
    head()->state = 0;
}

void slow_frame() {
    if (!g_slow_on.load(std::memory_order_relaxed)) return;
    test(now_s());
    const double t = now_s();
    if (frame_new.exchange(false)) frame_t = longest = 0;
    if (frame_t > 0) longest = std::max(longest, (t - frame_t) * 1000);
    frame_t = t;
}

void slow_second(double fps, double seconds) {
    if (!g_slow_on.load(std::memory_order_relaxed)) return;
    std::lock_guard<std::mutex> lk(mx);
    const double t = now_s(), gap = std::exchange(longest, 0.0);
    { std::lock_guard<std::mutex> r(ring_mx); marks.push_back({t, head()->written}); }
    while (marks.size() > (size_t)(MOST + BEFORE) + 20) marks.pop_front();
    const uint64_t disc = g_disc_bytes.load();
    const double mb = (double)(disc - disc_was) / 1048576 / std::max(0.1, seconds);
    disc_was = disc;
    const bool own = held > 0;
    if (own) --held;
    if (loading) {
        still = mb < 0.5 ? still + 1 : 0;
        if (still >= 3 || t - load_t > 30) loading = false;
    }
    const bool counts = !loading && mb < LOADS && t >= quiet_until && !os_paused() && !video_place().empty();
    // at 60 the pictures of the recording before are still being read: that must not make the next one
    const double least = rate * LOW;
    const bool low = counts && !own && !(rate > 30 && busy) && fps < least && (fps + fps_was) / 2 < least, jump = counts && !own && gap > JUMP;
    fps_was = fps;
    char b[160];
    std::snprintf(b, sizeof b, "speed: %.1f fps, longest frame %.1f ms, disc %.2f MB a second%s%s%s", fps, gap, mb, loading ? ", loading" : counts ? "" : ", not counted",
                  own ? ", held by the port itself" : "", low || jump ? ", SLOW" : "");
    slow_note(b);
    last[last_n++ % last.size()] = {fps, low};
    const int lows = (int)std::count_if(last.begin(), last.end(), [](const Second& s) { return s.low; });
    if (calm_first) {
        calm = low || jump ? 0 : calm + 1;
        if (calm >= CALM) calm_first = false;
    }
    if (!ev.on && !by_hand && !calm_first && (lows >= 3 || jump)) {
        char w[80];
        if (lows >= 3) std::snprintf(w, sizeof w, "under %.0f in %d of 5 seconds", least, lows);
        else std::snprintf(w, sizeof w, "one frame took %.0f ms", gap);
        const bool small = rate > 30 && !jump && std::none_of(last.begin(), last.end(), [](const Second& s) { return s.low && s.fps < 29; });
        begin(w, small && !moments.insert(video_place()).second ? 'f' : 'b');
        for (const Second& s : last) if (s.low && s.fps != fps) { ++ev.lows; ev.missing += rate - s.fps; ev.worst = std::min(ev.worst, s.fps); }
    }
    if (ev.on) {
        if (counts && !own) ev.worst = std::min(ev.worst, fps);
        if (low) { ++ev.lows; ev.missing += rate - fps; }
        if (counts && !own) ev.jump = std::max(ev.jump, gap);
        if (low || jump) ev.dip = t;
        if (t - ev.begun >= MOST) { finish("two minutes"); calm_first = true; calm = 0; }
        else if (t - ev.dip >= CALM) finish("fast again");
    }
    if (counts && !own && fps < BAD) { if (++very == 5 && !by_hand) { jobs.push_back({'!', "", t}); cv.notify_all(); } }
    else if (!own) very = 0;
}

static int picture_next() {                            // (under mx)
    if (pic_left.empty()) return -1;
    const int s = pic_left.back();
    pic_left.pop_back();
    ++pic_out;
    return s;
}
int slow_picture_slot() {
    if (!g_slow_on.load(std::memory_order_relaxed)) return -1;
    std::lock_guard<std::mutex> lk(mx);
    if (pic_due || pic_reading) return -1;
    const double t = now_s();
    if (ev.on && t - ev.begun > 3) {
        if (pic_later >= SLOW_PICTURES - ROUND || t - ev.begun < LATER[pic_later]) return -1;
        const int s = ROUND + pic_later++;
        pic_at[s] = t;
        return s;
    }
    if (t - pic_last < 0.5) return -1;
    pic_last = t;
    const int s = pic_round++ % ROUND;
    pic_at[s] = t;
    return s;
}
int slow_picture_wanted() {
    if (!ring) return -1;
    std::lock_guard<std::mutex> lk(mx);
    if (!pic_reading || ++pic_turn % 6) return -1;     // one each tenth of a second
    return picture_next();
}
bool slow_pictures_due(int& slot) {
    if (!ring) return false;
    std::lock_guard<std::mutex> lk(mx);
    slot = pic_reading ? picture_next() : -1;
    return pic_due || slot >= 0;
}
void slow_picture_read(int slot, int w, int h, const uint8_t* rgba) {
    std::lock_guard<std::mutex> lk(mx);
    pixels.push_back({slot, w, h, std::vector<uint8_t>(rgba, rgba + (size_t)w * h * 4)});
    if (--pic_out <= 0 && pic_left.empty()) pic_reading = false;
    cv.notify_all();
}
