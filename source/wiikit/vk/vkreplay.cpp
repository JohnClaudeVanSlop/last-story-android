// wiikit — draws a captured file (video.cpp's WIIKIT_CAPTURE) with Vulkan.
//
//   vkreplay FILE.cap OUTDIR            each frame as OUTDIR/NNN.png, as WIIKIT_REPLAY does with OpenGL
//   vkreplay FILE.cap - --time N        no pictures: the frames once, then N times without a pause
//   --scale N   --device NAME   --driver FILE   --spirv DIR   --pipelines FILE   --debug   --no-dual
//   --small                             the vertices in the short form, as the game sends them now (as WIIKIT_REPLAY_SMALL: the captures are older)
//
// The file holds the game's pictures: it stays where the game does.
#include "vkgx.h"
#include "video.h"
#include <zlib.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

namespace {
using Clock = std::chrono::steady_clock;
double ms_since(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

[[noreturn]] void die(const char* what, const std::string& of = "") {
    std::fprintf(stderr, "vkreplay: %s%s\n", what, of.c_str());
    std::_Exit(1);
}

void png(const std::string& path, int w, int h, const uint8_t* rgba) {
    std::vector<uint8_t> rows;
    rows.reserve((size_t)h * (w * 3 + 1));
    for (int y = 0; y < h; ++y) {
        rows.push_back(0);
        for (int x = 0; x < w; ++x, rgba += 4) rows.insert(rows.end(), rgba, rgba + 3);        // the screen shows no alpha
    }
    uLongf n = compressBound((uLong)rows.size());
    std::vector<uint8_t> z(n);
    compress2(z.data(), &n, rows.data(), (uLong)rows.size(), 1);
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) die("cannot write ", path);
    auto be = [](uint8_t* p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = (uint8_t)v; };
    auto chunk = [&](const char* kind, const uint8_t* p, uint32_t len) {
        uint8_t b[4];
        be(b, len); std::fwrite(b, 1, 4, f);
        std::fwrite(kind, 1, 4, f);
        if (len) std::fwrite(p, 1, len, f);
        uLong c = crc32(crc32(0, nullptr, 0), (const Bytef*)kind, 4);
        if (len) c = crc32(c, p, len);
        be(b, (uint32_t)c); std::fwrite(b, 1, 4, f);
    };
    std::fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    uint8_t head[13] = {0, 0, 0, 0, 0, 0, 0, 0, 8, 2, 0, 0, 0};
    be(head, (uint32_t)w); be(head + 4, (uint32_t)h);
    chunk("IHDR", head, 13);
    chunk("IDAT", z.data(), (uint32_t)n);
    chunk("IEND", nullptr, 0);
    std::fclose(f);
}

// The vertices taken out of a record, to lie where the chip reads them (as if the game had written them there).
// to: null to count only. at: the place in that memory, moved on
template <class T> T rd(const uint8_t*& p);
std::vector<uint8_t> taken_out(const std::vector<uint8_t>& in, uint8_t* to, size_t& at);

std::string out;
int frame = 0;
bool pictures = true;

// video.cpp's narrowed(): the large vertices of a record as small ones, where nothing is lost by it
template <class T> T rd(const uint8_t*& p) { T v;  std::memcpy(&v, p, sizeof v); p += sizeof v; return v; }
std::vector<uint8_t> narrowed(const std::vector<uint8_t>& in) {
    std::vector<uint8_t> to;
    for (const uint8_t *p = in.data(), *end = p + in.size(); p < end;) {
        const uint8_t* at = p;
        switch (*p++) {
        case VC_BP: case VC_TEXDROP: p += 4; break;
        case VC_XF: { p += 2; const uint16_t n = rd<uint16_t>(p); p += 4u * n; break; }
        case VC_TEXBIND: case VC_TEXEFB: p += 5; break;
        case VC_FRAME: case VC_DRAWDONE: break;
        case VC_TEXUP: {
            p += 5;
            const int w = rd<uint16_t>(p), h = rd<uint16_t>(p), levels = rd<uint8_t>(p);
            for (int l = 0; l < levels; ++l) p += (size_t)std::max(1, w >> l) * std::max(1, h >> l) * 4;
            break;
        }
        case VC_DRAW: {
            ++p;
            const uint8_t fl = rd<uint8_t>(p);
            const uint32_t pieces = rd<uint32_t>(p);
            const size_t size = fl & VTX_SMALL ? sizeof(SVtx) : sizeof(GVtx), before = to.size();
            bool fits = !(fl & (VTX_NBT | VTX_SMALL));
            to.insert(to.end(), at, p);
            to[to.size() - 5] = (uint8_t)(fl | VTX_SMALL);
            for (uint32_t i = 0; i < pieces; ++i) {
                const uint8_t* n_at = p;
                const uint32_t n = rd<uint32_t>(p);
                if (fits) to.insert(to.end(), n_at, p);
                for (uint32_t k = 0; k < n; ++k, p += size) {
                    if (!fits) continue;
                    GVtx g, back;
                    SVtx s;
                    std::memcpy(&g, p, sizeof g);
                    std::memcpy(s.pos, g.pos, sizeof s.pos); std::memcpy(s.mtx, g.mtx, sizeof s.mtx); std::memcpy(s.col, g.col, sizeof s.col);
                    std::memcpy(s.nrm, g.nrm, sizeof s.nrm); std::memcpy(s.tc, g.tc, sizeof s.tc);
                    vtx_widen(&s, back);
                    if (std::memcmp(&back, &g, sizeof g)) fits = false;
                    else to.insert(to.end(), (const uint8_t*)&s, (const uint8_t*)&s + sizeof s);
                }
            }
            if (fits) continue;
            to.resize(before);
            break;
        }
        default: die("a record with an unknown byte");
        }
        to.insert(to.end(), at, p);
    }
    return to;
}
std::vector<uint8_t> taken_out(const std::vector<uint8_t>& in, uint8_t* to, size_t& at) {
    std::vector<uint8_t> o;
    for (const uint8_t *p = in.data(), *end = p + in.size(); p < end;) {
        const uint8_t* from = p;
        switch (*p++) {
        case VC_BP: case VC_TEXDROP: p += 4; break;
        case VC_XF: { p += 2; const uint16_t n = rd<uint16_t>(p); p += 4u * n; break; }
        case VC_TEXBIND: case VC_TEXEFB: p += 5; break;
        case VC_FRAME: case VC_DRAWDONE: break;
        case VC_TEXUP: {
            p += 5;
            const int w = rd<uint16_t>(p), h = rd<uint16_t>(p), levels = rd<uint8_t>(p);
            for (int l = 0; l < levels; ++l) p += (size_t)std::max(1, w >> l) * std::max(1, h >> l) * 4;
            break;
        }
        case VC_DRAW: {
            ++p;
            const uint8_t fl = rd<uint8_t>(p);
            const uint32_t pieces = rd<uint32_t>(p);
            const size_t size = fl & VTX_SMALL ? sizeof(SVtx) : sizeof(GVtx);
            o.insert(o.end(), from, p);
            o[o.size() - 5] = (uint8_t)(fl | VTX_PLACED);
            at = (at + size - 1) / size * size;
            const uint32_t first = (uint32_t)at;
            o.insert(o.end(), (const uint8_t*)&first, (const uint8_t*)&first + 4);
            for (uint32_t i = 0; i < pieces; ++i) {
                const uint8_t* n_at = p;
                const uint32_t n = rd<uint32_t>(p);
                o.insert(o.end(), n_at, p);
                if (to) std::memcpy(to + at, p, n * size);
                at += n * size;
                p += n * size;
            }
            continue;
        }
        default: die("a record with an unknown byte");
        }
        o.insert(o.end(), from, p);
    }
    return o;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) die("vkreplay FILE.cap OUTDIR|- [--time N] [--scale N] [--device NAME] [--driver FILE] [--spirv DIR] [--pipelines FILE] [--debug] [--no-dual]");
    VkGxOptions o;
    int timed = 0;
    bool small = false, place = false;
    double scale = 0;
    for (int i = 3; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&] { if (++i >= argc) die("a value is missing after ", a); return std::string(argv[i]); };
        if (a == "--time") timed = std::max(1, std::atoi(next().c_str()));
        else if (a == "--scale") scale = std::atof(next().c_str());
        else if (a == "--device") o.device = next();
        else if (a == "--driver") o.driver = next();
        else if (a == "--spirv") o.spirv = next();
        else if (a == "--pipelines") o.pipelines = next();
        else if (a == "--debug") o.debug = true;
        else if (a == "--no-dual") o.no_dual = true;
        else if (a == "--small") small = true;
        else if (a == "--place") place = true;           // vertices where the chip reads them: no copy (the whole file at once)
        else die("what is ", a);
    }
    out = argv[2];
    pictures = out != "-" && !timed;
    FILE* f = std::fopen(argv[1], "rb");
    if (!f) die("no ", argv[1]);
    auto get = [&](void* p, size_t n) { if (std::fread(p, 1, n, f) != n) die("ends too early: ", argv[1]); };
    auto image = [&](uint32_t w, uint32_t h, uint32_t levels) {
        if (!w || !h || w > 8192 || h > 8192 || !levels || levels > 14) die("a texture of an impossible size");
        size_t n = 0;
        for (uint32_t l = 0; l < levels; ++l) n += (size_t)std::max(1u, w >> l) * std::max(1u, h >> l) * 4;
        std::vector<uint8_t> px(n);
        get(px.data(), n);
        return px;
    };
    auto want = [] { ++frame; return pictures; };
    auto show = [](const VkGxPicture& p) {
        char name[32];
        std::snprintf(name, sizeof name, "/%03d.png", frame);
        png(out + name, p.w, p.h, p.px.data());
    };
    vkgx_open(o);
    std::vector<std::vector<uint8_t>> kept;
    std::unique_ptr<VkGxState> start;
    int quarters = 4;
    for (int kind; (kind = std::fgetc(f)) != EOF;) {
        uint32_t v[4];
        if (kind == 'S') {
            get(v, 4);
            start = std::make_unique<VkGxState>();
            get(start.get(), sizeof *start);
            quarters = scale > 0 ? (int)std::lround(scale * 4) : v[0] >= 0x100 ? (int)v[0] - 0x100 : (int)v[0] * 4;
            quarters = std::clamp(quarters, 4, 24);
            vkgx_scale(quarters);
            vkgx_load(*start);
        } else if (kind == 'T') {
            get(v, 16);
            auto px = image(v[1], v[2], v[3]);
            vkgx_texture(v[0], (int)v[1], (int)v[2], (int)v[3], px.data());
        } else if (kind == 'E') {
            get(v, 16);
            auto px = image(v[1], v[2], 1);
            vkgx_copy(v[0], (int)v[1], (int)v[2], px.data());
        } else if (kind == 'C') {
            uint8_t scene;
            get(&scene, 1);
            get(v, 4);
            std::vector<uint8_t> data(v[0]);
            get(data.data(), v[0]);
            if (small) data = narrowed(data);
            if (!place) vkgx_run(data.data(), data.size(), want, show);
            if (timed || place) kept.push_back(std::move(data));
        } else die("an unknown part in ", argv[1]);
    }
    std::fclose(f);
    if (place) {
        size_t n = 0;
        for (auto& d : kept) taken_out(d, nullptr, n);
        uint8_t* to = vkgx_place(n);
        n = 0;
        for (auto& d : kept) { d = taken_out(d, to, n); vkgx_run(d.data(), d.size(), want, show); }
    }
    vkgx_finish();
    VkGxStats s = vkgx_stats(true);
    const double n1 = (double)std::max<uint64_t>(1, s.frames);
    std::printf("replayed %llu frames at x%g: %.0f draws, %.0f calls, %.1f passes, %.1f copies, %.1f uploads (%.0f KB), %.0f sets, %.0f KB of uniforms a frame; "
                "%llu programs, %llu pipelines in %.0f ms; second alpha %llu, logic operations missing %llu; faults %llu\n",
                (unsigned long long)s.frames, quarters / 4.0, s.draws / n1, s.calls / n1, s.passes / n1, s.copies / n1, s.uploads / n1, s.upload_bytes / n1 / 1024,
                s.sets / n1, s.uniforms / n1 / 1024, (unsigned long long)s.programs, (unsigned long long)s.pipelines, s.build_ms,
                (unsigned long long)s.two_alphas, (unsigned long long)s.no_logic, (unsigned long long)vkgx_errors());
    if (timed && start) {
        const int before = frame;
        auto t0 = Clock::now();
        double cpu = 0;
        for (int i = 0; i < timed; ++i) {
            vkgx_load(*start);
            auto c0 = Clock::now();
            for (auto& d : kept) vkgx_run(d.data(), d.size(), want, show);
            cpu += ms_since(c0);
        }
        vkgx_finish();
        const double all = ms_since(t0), n = frame - before;
        s = vkgx_stats(true);
        std::printf("timed: %.0f frames at x%g, %.2f ms a frame; the renderer's thread %.2f ms of work, %.2f waiting; the chip %.2f ms\n",
                    n, quarters / 4.0, all / n, (cpu - s.wait_ms) / n, s.wait_ms / n, s.gpu_ms / std::max(1, s.gpu_frames));
        const double whole = 640.0 * 528 * quarters * quarters / 16;
        std::printf("a frame of these: %.0f draws, %.1f passes (%.1f with depth, %.1f not foreseen) over %.1f whole pictures, %.1f uploads (%.0f KB), %.0f sets, %.0f KB of uniforms, %.0f vertices (%.0f KB)\n",
                    s.draws / n, s.passes / n, s.with_depth / n, s.blind / n, s.pixels / n / whole, s.uploads / n, s.upload_bytes / n / 1024, s.sets / n, s.uniforms / n / 1024, s.vertices / n, s.vertex_bytes / n / 1024);
    }
    std::fflush(stdout);
    const uint64_t bad = vkgx_errors();
    vkgx_close();
    std::_Exit(bad ? 1 : 0);
}
