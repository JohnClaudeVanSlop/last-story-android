// wiikit runtime: pictures of a texture pack in place of the game's own (hdtex.h).
#include "hdtex.h"
#include "gxtex.h"
#include "rt.h"
#include "vkgl.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
double ms_since(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

// ---- XXH64, seed 0: the sum the names are made of ------------------------------------------------------------------
constexpr uint64_t P1 = 0x9E3779B185EBCA87ull, P2 = 0xC2B2AE3D27D4EB4Full, P3 = 0x165667B19E3779F9ull, P4 = 0x85EBCA77C2B2AE63ull, P5 = 0x27D4EB2F165667C5ull;
uint64_t rol(uint64_t v, int n) { return v << n | v >> (64 - n); }
uint64_t le64(const uint8_t* p) { uint64_t v; std::memcpy(&v, p, 8); return v; }
uint32_t le32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }
uint64_t xround(uint64_t a, uint64_t v) { return rol(a + v * P2, 31) * P1; }
uint64_t xxh64(const uint8_t* p, size_t n) {
    const uint8_t* const end = p + n;
    uint64_t h;
    if (n >= 32) {
        uint64_t a = P1 + P2, b = P2, c = 0, d = 0 - P1;
        for (; end - p >= 32; p += 32) { a = xround(a, le64(p)); b = xround(b, le64(p + 8)); c = xround(c, le64(p + 16)); d = xround(d, le64(p + 24)); }
        h = rol(a, 1) + rol(b, 7) + rol(c, 12) + rol(d, 18);
        for (uint64_t v : {a, b, c, d}) h = (h ^ xround(0, v)) * P1 + P4;
    } else h = P5;
    h += n;
    for (; end - p >= 8; p += 8) h = rol(h ^ xround(0, le64(p)), 27) * P1 + P4;
    if (end - p >= 4) { h = rol(h ^ le32(p) * P1, 23) * P2 + P3; p += 4; }
    for (; p < end; ++p) h = rol(h ^ *p * P5, 11) * P1;
    h ^= h >> 33; h *= P2; h ^= h >> 29; h *= P3; h ^= h >> 32;
    return h;
}

// The three ways a file may be named: exactly; for any palette; for any picture with this palette
struct Names { std::string exact, any_pal, any_tex; };
Names names_of(uint32_t fmt, int w, int h, bool mips, const uint8_t* src, size_t bytes, const uint8_t* pal, int entries) {
    char a[64], t[24], p[24] = "", f[12];
    std::snprintf(a, sizeof a, "tex1_%dx%d%s", w, h, mips ? "_m" : "");
    std::snprintf(t, sizeof t, "_%016llx", (unsigned long long)xxh64(src, bytes));
    std::snprintf(f, sizeof f, "_%u", fmt);
    if (pal && entries) {                                // of the palette only what the picture uses, from the lowest to the highest
        uint32_t lo = 0xFFFF, hi = 0;
        auto see = [&](uint32_t v) { lo = std::min(lo, v); hi = std::max(hi, v); };
        if (entries == 16) for (size_t i = 0; i < bytes; ++i) see(src[i] & 15), see(src[i] >> 4);
        else if (entries == 256) for (size_t i = 0; i < bytes; ++i) see(src[i]);
        else for (size_t i = 0; i + 1 < bytes; i += 2) see(((uint32_t)src[i] << 8 | src[i + 1]) & 0x3FFF);
        if (lo <= hi && hi < (uint32_t)entries) std::snprintf(p, sizeof p, "_%016llx", (unsigned long long)xxh64(pal + 2 * lo, 2 * (size_t)(hi + 1 - lo)));
    }
    Names n;
    n.exact = std::string(a) + t + p + f;
    if (p[0]) { n.any_pal = std::string(a) + t + "_$" + f; n.any_tex = std::string(a) + "_$" + p + f; }
    return n;
}

// ---- the pack ------------------------------------------------------------------------------------------------------
std::atomic<bool> on{false}, listed{false};
std::vector<std::string> files;                          // written before `listed`, only read after it
std::unordered_map<std::string, int> by_name;
std::atomic<uint32_t> n_asked{0}, n_read{0}, n_bad{0}, n_seen{0}, n_met{0};
std::atomic<uint64_t> read_bytes{0}, read_us{0}, read_most_us{0};

struct Ask { int file; uint32_t id, ups; int w, h; };
std::mutex mx;
std::condition_variable cv;
std::deque<Ask> asks;
std::deque<HdReady> done;
std::mutex notes_mx;
std::unordered_map<uint64_t, int> notes;                 // id and which upload: the file

// a DDS file, every size in it checked against the file's own. w, h: the game's size
bool dds_parse(HdPicture& p, int gw, int gh, std::string& why) {
    std::vector<uint8_t>& d = p.file;
    if (d.size() < 128 || std::memcmp(d.data(), "DDS ", 4) || le32(&d[4]) != 124) { why = "not a DDS file"; return false; }
    const uint32_t h = le32(&d[12]), w = le32(&d[16]), pf = le32(&d[80]), cc = le32(&d[84]);
    uint32_t mips = std::max(1u, le32(&d[28]));
    size_t at = 128;
    size_t unit = 16;
    if (!w || !h || w > 16384 || h > 16384 || mips > 15) { why = "its size"; return false; }
    if (!(pf & 4)) {                                     // not a named format: 32 bits a pixel, or nothing
        if (le32(&d[88]) != 32) { why = "its pixels"; return false; }
        const uint32_t r = le32(&d[92]), b = le32(&d[100]);
        if (le32(&d[96]) != 0xFF00 || !((r == 0xFF && b == 0xFF0000) || (r == 0xFF0000 && b == 0xFF))) { why = "its order of colours"; return false; }
        const bool turned = r != 0xFF, solid = !(pf & 1);      // blue first; no alpha
        if (turned || solid) for (size_t i = 128; i + 4 <= d.size(); i += 4) {
            uint32_t v = le32(&d[i]);
            if (turned) v = (v & 0xFF00FF00u) | (v & 0xFF) << 16 | (v >> 16 & 0xFF);
            if (solid) v |= 0xFF000000u;
            std::memcpy(&d[i], &v, 4);
        }
        p.format = VKGL_RGBA8; unit = 0;
    } else if (!std::memcmp(&d[84], "DXT1", 4)) p.format = VKGL_BC1A, unit = 8;
    else if (!std::memcmp(&d[84], "DXT3", 4)) p.format = VKGL_BC2;
    else if (!std::memcmp(&d[84], "DXT5", 4)) p.format = VKGL_BC3;
    else if (!std::memcmp(&d[84], "DX10", 4)) {
        if (d.size() < 148) { why = "too short"; return false; }
        const uint32_t dx = le32(&d[128]);
        at = 148;
        if (dx >= 70 && dx <= 72) p.format = VKGL_BC1A, unit = 8;
        else if (dx >= 73 && dx <= 75) p.format = VKGL_BC2;
        else if (dx >= 76 && dx <= 78) p.format = VKGL_BC3;
        else if (dx >= 97 && dx <= 99) p.format = VKGL_BC7;
        else if (dx == 28 || dx == 29) p.format = VKGL_RGBA8, unit = 0;
        else { why = "format " + std::to_string(dx); return false; }
    } else { char b[16]; std::snprintf(b, sizeof b, "%08X", cc); why = std::string("format ") + b; return false; }
    for (uint32_t l = 0; l < mips; ++l) {
        const int lw = std::max(1, (int)(w >> l)), lh = std::max(1, (int)(h >> l));
        const size_t n = unit ? (size_t)((lw + 3) / 4) * (size_t)((lh + 3) / 4) * unit : (size_t)lw * (size_t)lh * 4;
        if (n > d.size() - at) break;                    // the file ends before: the levels so far
        p.levels.push_back({lw, lh, at, n});
        at += n;
        if (lw == 1 && lh == 1) break;
    }
    if (p.levels.empty()) { why = "too short"; return false; }
    static const int most = std::getenv("WIIKIT_HDMAX") ? std::max(1, std::atoi(std::getenv("WIIKIT_HDMAX"))) : 0;       // no more than so many times the game's size
    while (most && p.levels.size() > 1 && (p.levels[0].w > gw * most || p.levels[0].h > gh * most)) p.levels.erase(p.levels.begin());
    p.w = p.levels[0].w; p.h = p.levels[0].h;
    for (auto& l : p.levels) p.bytes += l.bytes;
    return true;
}

void reader() {
    for (;;) {
        Ask a;
        {
            std::unique_lock<std::mutex> lk(mx);
            cv.wait(lk, [] { return !asks.empty(); });
            a = asks.front();
            asks.pop_front();
        }
        const auto t0 = Clock::now();
        auto p = std::make_shared<HdPicture>();
        std::string why;
        const std::string& path = files[(size_t)a.file];
        bool ok = false;
        if (FILE* f = std::fopen(path.c_str(), "rb")) {
            std::fseek(f, 0, SEEK_END);
            const long n = std::ftell(f);
            std::fseek(f, 0, SEEK_SET);
            if (n > 0 && n < (512l << 20)) {
                p->file.resize((size_t)n);
                ok = std::fread(p->file.data(), 1, (size_t)n, f) == (size_t)n;
            }
            std::fclose(f);
            if (!ok) why = "it cannot be read";
            else ok = dds_parse(*p, a.w, a.h, why);
        } else why = "it cannot be opened";
        p->read_ms = (float)ms_since(t0);
        const uint64_t us = (uint64_t)(p->read_ms * 1000);
        read_us += us; read_bytes += p->file.size(); ++n_read;
        for (uint64_t m = read_most_us; us > m && !read_most_us.compare_exchange_weak(m, us);) {}
        if (!ok) { if (++n_bad <= 10) rt_log("hd textures: %s is left out: %s", fs::path(path).filename().string().c_str(), why.c_str()); p = nullptr; }
        std::lock_guard<std::mutex> lk(mx);
        done.push_back({a.id, a.ups, std::move(p)});
    }
}

void look_through(std::string folder) {
    const auto t0 = Clock::now();
    std::error_code ec;
    size_t png = 0, twice = 0;
    for (fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied | fs::directory_options::follow_directory_symlink, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (!it->is_regular_file(e2)) continue;
        const std::string name = it->path().filename().string();
        if (name.compare(0, 5, "tex1_")) continue;
        std::string ext = it->path().extension().string(), stem = it->path().stem().string();
        for (char& c : ext) c = (char)std::tolower((unsigned char)c);
        if (ext == ".png") { ++png; continue; }
        if (ext != ".dds" || stem.find("_mip") != std::string::npos) continue;
        if (stem.size() > 4 && !stem.compare(stem.size() - 4, 4, "_arb")) stem.resize(stem.size() - 4);
        if (by_name.emplace(stem, (int)files.size()).second) files.push_back(it->path().string());
        else ++twice;
    }
    rt_log("hd textures: %zu pictures in %s (%.0f ms)%s", files.size(), folder.c_str(), ms_since(t0), ec ? ", but not all of it could be read" : "");
    if (png) rt_log("hd textures: %zu PNG files are left out: only DDS is read", png);
    if (twice) rt_log("hd textures: %zu are there twice, the first counts", twice);
    listed.store(true, std::memory_order_release);
}

// ---- a pack to test with -------------------------------------------------------------------------------------------
const std::string make_to = std::getenv("WIIKIT_HDMAKE") ? std::getenv("WIIKIT_HDMAKE") : "";
struct Make { std::string name; int w, h; bool mips; std::vector<uint8_t> px; };
std::mutex make_mx;
std::condition_variable make_cv;
std::deque<Make> makes;
std::unordered_set<std::string> made;

// BC3: the alpha between its least and greatest, the colours along the box's diagonal. Plain, but of the right size and kind.
void bc3_block(const uint8_t px[64], uint8_t out[16]) {
    int lo[4] = {255, 255, 255, 255}, hi[4] = {0, 0, 0, 0};
    for (int i = 0; i < 16; ++i) for (int c = 0; c < 4; ++c) lo[c] = std::min(lo[c], (int)px[4 * i + c]), hi[c] = std::max(hi[c], (int)px[4 * i + c]);
    std::memset(out, 0, 16);
    out[0] = (uint8_t)hi[3]; out[1] = (uint8_t)lo[3];
    if (hi[3] > lo[3]) {
        uint64_t bits = 0;
        for (int i = 0; i < 16; ++i) {
            const int k = ((hi[3] - px[4 * i + 3]) * 14 + hi[3] - lo[3]) / (2 * (hi[3] - lo[3]));        // 0 the greatest .. 7 the least
            bits |= (uint64_t)(k == 0 ? 0 : k == 7 ? 1 : k + 1) << (3 * i);
        }
        for (int i = 0; i < 6; ++i) out[2 + i] = (uint8_t)(bits >> (8 * i));
    }
    auto pack = [](const int* c) { return (uint16_t)((c[0] * 31 + 127) / 255 << 11 | (c[1] * 63 + 127) / 255 << 5 | (c[2] * 31 + 127) / 255); };
    uint16_t a = pack(hi), b = pack(lo);
    uint32_t bits = 0;
    const int dr = hi[0] - lo[0], dg = hi[1] - lo[1], db = hi[2] - lo[2], len = dr * dr + dg * dg + db * db;
    if (a != b && len) for (int i = 0; i < 16; ++i) {
        const int v = (hi[0] - px[4 * i]) * dr + (hi[1] - px[4 * i + 1]) * dg + (hi[2] - px[4 * i + 2]) * db, k = std::clamp((v * 6 + len) / (2 * len), 0, 3);
        bits |= (uint32_t)(k == 0 ? 0 : k == 3 ? 1 : k + 1) << (2 * i);
    }
    std::memcpy(out + 8, &a, 2); std::memcpy(out + 10, &b, 2); std::memcpy(out + 12, &bits, 4);
}
void maker() {
    static const int scale = std::getenv("WIIKIT_HDMAKE_SCALE") ? std::clamp(std::atoi(std::getenv("WIIKIT_HDMAKE_SCALE")), 1, 16) : 4;
    static const bool tint = std::getenv("WIIKIT_HDMAKE_TINT") && std::getenv("WIIKIT_HDMAKE_TINT")[0] == '1';          // green, to see what is replaced
    for (;;) {
        Make m;
        {
            std::unique_lock<std::mutex> lk(make_mx);
            make_cv.wait(lk, [] { return !makes.empty(); });
            m = std::move(makes.front());
            makes.pop_front();
        }
        int w = m.w * scale, h = m.h * scale;
        std::vector<uint8_t> px((size_t)w * h * 4);
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {             // smoothed between the game's pixels
            const float fx = ((float)x + 0.5f) / (float)scale - 0.5f, fy = ((float)y + 0.5f) / (float)scale - 0.5f;
            const int x0 = (int)std::floor(fx), y0 = (int)std::floor(fy);
            const float ax = fx - (float)x0, ay = fy - (float)y0;
            auto at = [&](int xx, int yy, int c) { return (float)m.px[((size_t)std::clamp(yy, 0, m.h - 1) * m.w + std::clamp(xx, 0, m.w - 1)) * 4 + c]; };
            for (int c = 0; c < 4; ++c) {
                float v = (at(x0, y0, c) * (1 - ax) + at(x0 + 1, y0, c) * ax) * (1 - ay) + (at(x0, y0 + 1, c) * (1 - ax) + at(x0 + 1, y0 + 1, c) * ax) * ay;
                if (tint && (c == 0 || c == 2)) v *= 0.5f;
                px[((size_t)y * w + x) * 4 + c] = (uint8_t)(v + 0.5f);
            }
        }
        std::vector<uint8_t> out(148);
        uint32_t levels = 0;
        for (int lw = w, lh = h;;) {
            for (int y = 0; y < lh; y += 4) for (int x = 0; x < lw; x += 4) {
                uint8_t block[64], enc[16];
                for (int j = 0; j < 4; ++j) for (int i = 0; i < 4; ++i) std::memcpy(block + 4 * (4 * j + i), &px[((size_t)std::min(y + j, lh - 1) * lw + std::min(x + i, lw - 1)) * 4], 4);
                bc3_block(block, enc);
                out.insert(out.end(), enc, enc + 16);
            }
            ++levels;
            if (lw == 1 && lh == 1) break;
            const int nw = std::max(1, lw / 2), nh = std::max(1, lh / 2);
            std::vector<uint8_t> next((size_t)nw * nh * 4);
            for (int y = 0; y < nh; ++y) for (int x = 0; x < nw; ++x) for (int c = 0; c < 4; ++c) {
                int s = 0;
                for (int j = 0; j < 2; ++j) for (int i = 0; i < 2; ++i) s += px[((size_t)std::min(2 * y + j, lh - 1) * lw + std::min(2 * x + i, lw - 1)) * 4 + c];
                next[((size_t)y * nw + x) * 4 + c] = (uint8_t)((s + 2) / 4);
            }
            px = std::move(next); lw = nw; lh = nh;
        }
        auto put = [&](size_t at, uint32_t v) { std::memcpy(&out[at], &v, 4); };
        std::memset(out.data(), 0, 148);
        std::memcpy(out.data(), "DDS ", 4); put(4, 124); put(8, 0xA1007); put(12, (uint32_t)h); put(16, (uint32_t)w); put(20, (uint32_t)((w + 3) / 4 * ((h + 3) / 4) * 16)); put(28, levels);
        put(76, 32); put(80, 4); std::memcpy(&out[84], "DX10", 4); put(108, 0x401008); put(128, 77); put(132, 3); put(140, 1);
        if (FILE* f = std::fopen((make_to + "/" + m.name + ".dds").c_str(), "wb")) { std::fwrite(out.data(), 1, out.size(), f); std::fclose(f); }
    }
}
}  // namespace

void hdtex_begin(const char* folder) {
    static std::once_flag once;
    if (!folder || !*folder) return;
    std::call_once(once, [&] {
        on = true;
        std::thread([f = std::string(folder)] { look_through(f); reader(); }).detach();
        std::thread([] { while (!listed.load(std::memory_order_acquire)) std::this_thread::sleep_for(std::chrono::milliseconds(20)); reader(); }).detach();
    });
}
bool hdtex_on() { return on.load(std::memory_order_relaxed); }

void hdtex_note(uint32_t id, uint32_t ups, uint32_t fmt, int w, int h, bool mips, const uint8_t* src, size_t bytes, const uint8_t* pal, int entries) {
    static FILE* list = std::getenv("WIIKIT_HDNAMES") ? std::fopen(std::getenv("WIIKIT_HDNAMES"), "w") : nullptr;     // tests: every name met
    while (!listed.load(std::memory_order_acquire)) std::this_thread::sleep_for(std::chrono::milliseconds(1));          // at the start only
    const Names n = names_of(fmt, w, h, mips, src, bytes, pal, entries);
    ++n_seen;
    int found = -1;
    for (const std::string* s : {&n.exact, &n.any_pal, &n.any_tex}) {
        if (s->empty()) continue;
        if (auto it = by_name.find(*s); it != by_name.end()) { found = it->second; break; }
    }
    if (list) { std::fprintf(list, "%s %s\n", n.exact.c_str(), found < 0 ? "-" : "yes"); std::fflush(list); }
    if (found < 0) return;
    ++n_met;
    std::lock_guard<std::mutex> lk(notes_mx);
    notes[(uint64_t)id << 32 | ups] = found;
}
int hdtex_take(uint32_t id, uint32_t ups) {
    std::lock_guard<std::mutex> lk(notes_mx);
    auto it = notes.find((uint64_t)id << 32 | ups);
    if (it == notes.end()) return -1;
    const int f = it->second;
    notes.erase(it);
    return f;
}
void hdtex_ask(int file, uint32_t id, uint32_t ups, int w, int h) {
    ++n_asked;
    { std::lock_guard<std::mutex> lk(mx); asks.push_back({file, id, ups, w, h}); }
    cv.notify_one();
}
bool hdtex_ready(HdReady& out) {
    std::lock_guard<std::mutex> lk(mx);
    if (done.empty()) return false;
    out = std::move(done.front());
    done.pop_front();
    return true;
}
std::string hdtex_report() {
    char b[256];
    const uint32_t r = n_read;
    size_t wait;
    { std::lock_guard<std::mutex> lk(mx); wait = asks.size(); }
    std::snprintf(b, sizeof b, "%u textures met, %u of them in the pack; read %u (%.0f MB, %.1f ms each, longest %.1f), %u waiting, %u bad",
                  (unsigned)n_seen, (unsigned)n_met, r, (double)read_bytes / 1048576.0, r ? (double)read_us / 1000.0 / r : 0.0, (double)read_most_us / 1000.0, (unsigned)wait, (unsigned)n_bad);
    return b;
}

bool hdtex_making() { return !make_to.empty(); }
void hdtex_make(uint32_t fmt, int w, int h, bool mips, const uint8_t* src, size_t bytes, const uint8_t* pal, int entries, const uint8_t* rgba) {
    static std::once_flag once;
    std::call_once(once, [] { std::error_code ec; fs::create_directories(make_to, ec); for (int i = 0; i < 4; ++i) std::thread(maker).detach(); });
    std::string name = names_of(fmt, w, h, mips, src, bytes, pal, entries).exact;
    if (!made.insert(name).second) return;
    Make m{std::move(name), w, h, mips, std::vector<uint8_t>(rgba, rgba + (size_t)w * h * 4)};
    { std::lock_guard<std::mutex> lk(make_mx); makes.push_back(std::move(m)); }
    make_cv.notify_one();
}
