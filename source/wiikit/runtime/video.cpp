// wiikit runtime — the renderer: a window, and the GX record drawn with OpenGL 4.5,
// or with OpenGL ES 3.2 (gles.cpp; g_es here marks what the two do differently),
// or with Vulkan 1.3 (vkgl.cpp; g_vk: draw_vk in place of draw).
//
// It runs on the host's main thread, which owns the window and the GL
// context; the game runs on its own threads and hands over its GX record
// (video.h) in chunks, at most --frames-ahead frames ahead. The renderer keeps a mirror
// of the BP and XF registers from the record and turns each draw into GL
// state and a program generated from the TEV configuration (gxshader.cpp).
//
// The EFB is a framebuffer of 640 x 528 (times --scale), stored top row
// first as on the console. EFB copies stay on the host GPU: to the XFB they
// become the frames VI shows, by address; to textures they are converted to
// what the target format would decode to, and the game's later binds of that
// address find them (gx.cpp). On each VI retrace the XFB that VI's top-field
// register names is presented on a 4:3 or 16:9 screen (SYSCONF), as large as
// the window allows.
#ifdef __LLVM_INSTR_PROFILE_GENERATE
extern "C" int __llvm_profile_write_file(void);
extern "C" void __llvm_profile_set_filename(const char*);
#endif
#include "video.h"
#include "snap.h"
#include "slow.h"
#include "gxtex.h"
#include "hdtex.h"
#include "inbetween.h"
#include "taps.h"
#include "gl.h"
#include "vkgl.h"
#include "rt.h"
#ifdef __ANDROID__
#include <android/native_window.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>
#endif
#include <time.h>
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <bit>
#include <array>
#include <chrono>
#include <map>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#define WIIKIT_GL_DEFINE(T, n) T n = nullptr;
WIIKIT_GL_FUNCS(WIIKIT_GL_DEFINE)
#undef WIIKIT_GL_DEFINE

VideoPerf g_vperf;
static const char* slow_alt = std::getenv("WIIKIT_SLOWALT");      // FROM,EVERY: the slowdown recorder on and off in turns of EVERY seconds, as in play (without WIIKIT_PERF)
static const bool perf_asked = std::getenv("WIIKIT_PERF") != nullptr && !slow_alt;
bool g_vperf_on = perf_asked;                           // also while the slowdown recorder is on (slow.h)

#ifdef _WIN32
// A laptop with two graphics chips runs an OpenGL program on the weaker one
// unless the program asks: The Last Story came out black on an Iris Xe with
// a 2021 driver, right on the same laptop's NVIDIA chip.
extern "C" {
__declspec(dllexport) unsigned long NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#else
#define _popen popen
#define _pclose pclose
#endif

std::string gx_shader_key(const uint32_t* bp, const uint32_t* xf, uint8_t vflags);
void gx_shader_gen(const uint32_t* bp, const uint32_t* xf, uint8_t vflags, std::string& vs, std::string& fs);

namespace {

VideoOptions opt;
constexpr int EFB_W = 640, EFB_H = 528;
using Clock = GameClock;

// ---- the vertices' blocks (video.h) ---------------------------------------------------------------
std::mutex vtx_mx;
std::condition_variable vtx_cv;
bool vtx_ready = false;                            // the renderer is there: what a block is made of is known
std::vector<VtxBlock*> vtx_free;
uint32_t vtx_made = 0;

// ---- the queue from the game ------------------------------------------------------------------
struct Chunk { Record data; int frames; bool readback = false; uint32_t copy = 0; Clock::time_point at{}; bool scene = false; std::shared_ptr<VideoCopies> copies{}; };   // copy: video_copy_read's
std::mutex qmx;
std::condition_variable q_space;
std::deque<Chunk> q;
std::vector<Record> spare;           // record buffers to reuse (under qmx)
int q_frames = 0;
SDL_Semaphore* wake = nullptr;
std::atomic<uint32_t> xfb_addr{0}, retraces{0}, vi_lines{480};
// an EFB read-back asked for by the CPU (video_efb_read), done in the queue's order
std::mutex rb_mx;
std::condition_variable rb_cv;
bool rb_ready = false;
std::vector<uint32_t>*rb_argb = nullptr, *rb_z = nullptr;
std::vector<uint8_t>* rb_rgba = nullptr;           // video_copy_read's
int rb_w = 0, rb_h = 0;
std::mutex pad_mx;
PadState pad;
ClassicState classic[4];

// ---- GX state, as the record left it --------------------------------------------------------
uint32_t bp[0x100], xf[0x1058];
uint32_t xf_lo = 0, xf_hi = 0x1058;                // XF words not yet uploaded
int32_t tev_reg[4][4], tev_konst[4][4];

struct PSUniforms {                                // gxshader.cpp's uniform block PS (std140)
    int32_t reg[4][4], konst[4][4], alpha[4];
    float texdim[8][4];
    int32_t indscale[4][4], indmtx[6][4];
    int32_t fogi[4];
    float fogf[4], fogk[3][4];
};
static_assert(sizeof(PSUniforms) == VKGL_PS_BYTES);
// Vulkan: what changed since the last draw: XF memory, the pixel uniforms, the registers that shape the program, the textures
bool vk_mat = true, vk_rest = true, vk_ps = true, vk_prog = true, vk_tex = true;       // (XF memory: the matrices, and the rest)
bool vk_whole = false;                             // WIIKIT_VKTRY=32
bool vk_lean = true;                               // WIIKIT_VKTRY=64: copies nobody reads, and what a pass loads for nothing, as before
uint64_t vk_unread = 0;                            // copies left out
void vk_all() { vk_mat = vk_rest = vk_ps = vk_prog = vk_tex = true; }

// ---- GL objects -------------------------------------------------------------------------------
SDL_Window* win = nullptr;
int Q = 4;                                         // EFB scale in quarters: 9 is 2.25 times, 1440 x 1188, 1080 lines for the console's 480
int px(int v) { return v * Q / 4; }                // an EFB position at scale; sizes as differences, so that what meets still does
int quarters(double scale, int least = 4) { return scale > 0 ? std::clamp((int)std::lround(scale * 4), least, 24) : 0; }
int scene_scale = 0;                               // Q in cutscenes; 0: the same
int play_scale = 4;                                // Q outside cutscenes
GLuint efb_fbo, efb_col, efb_dep, copy_fbo, vao, empty_vao, vbo, quad_ibo, xf_ubo, ps_ubo, samplers[8];
GLuint copy_prog;
GLint copy_rect_loc, copy_mode_loc;
constexpr size_t VBO_CAP = 64u << 20;
size_t vbo_off = 0, vbo_q = 0;                     // vbo_q: the quarter being filled
GLuint vao_small = 0, vao_now = 0;                 // for SVtx; the one bound
void use_vao(GLuint a) { if (a != vao_now) { vao_now = a; glBindVertexArray(a); } }
constexpr size_t vtx_bytes(uint8_t vflags) { return vflags & VTX_SMALL ? sizeof(SVtx) : sizeof(GVtx); }
// The vertex buffer is a ring mapped once, persistently: draws copy their
// vertices straight into it. glBufferSubData into a buffer the GPU is still
// reading makes the driver order a copy between draws, and at thousands of
// draws a frame the GPU spends its time waiting on those. The ring is fenced
// in quarters: a quarter is written again only when the GPU is done with it.
uint8_t* vbo_ptr = nullptr;
bool vbo_mapped = true;                            // false: ES without persistent mapping, vbo_ptr is ours and each draw is sent
GLsync vbo_fence[4] = {};
constexpr size_t VBO_QUARTER = VBO_CAP / 4;
PSUniforms ps_last;
bool ps_valid = false;
uint32_t sampler_mode[8][2];
bool sampler_set[8];

struct Hd { GLuint name = 0; int file = -1, levels = 0, steps = 0; size_t bytes = 0; uint32_t ups = 0; uint64_t used = 0; bool asked = false; };     // a pack's picture (hdtex.h); steps: how often twice the game's size
struct Tex { GLuint name = 0; int w = 0, h = 0, levels = 0, scale = 4; bool packed = false; Hd hd; };   // scale: of an EFB copy, the EFB's then
std::unordered_map<uint32_t, Tex> texs;            // decoded textures, by id
std::unordered_map<uint32_t, Tex> efb_copies;      // EFB copies to texture, by address
std::unordered_map<uint32_t, Tex> xfbs;            // EFB copies to the XFB, by address
uint64_t map_src[8];                               // per map: texture id, or 1 << 32 | EFB copy address
uint32_t last_xfb = 0;
std::unordered_map<std::string, GLuint> programs;       // by the registers that shape the code (gx_shader_key)
// by the code itself: registers a game rewrites with bits the generator
// ignores give new keys for the same code, and a link costs milliseconds
// (Crystal Bearers: 1 160 keys for 396 programs in its title's first minute)
std::unordered_map<std::string, GLuint> programs_by_source;

struct Counters { uint64_t frames, presents, draws, programs, linked, cached, two_alphas, logic; } cnt;
bool dump_ps = false;                              // WIIKIT_SHADERDUMP: log the next uniforms

// ---- in-between frames (inbetween.h) ----------------------------------------------------------
// While it is on, each frame's record is kept until the frame is drawn, with
// what each draw read from XF memory. Then the record is drawn once more,
// each draw halfway to where it was a frame earlier, into an EFB, EFB copies
// and an XFB of its own. Nothing of that is seen by the game: no copy
// replaces the frame's own, no draw-done is told, no register stays changed.
// VI's flip to the frame shows the halfway picture first, and the frame
// itself at the next retrace (present): one retrace, 16.7 ms, later.
struct GxState { uint32_t bp[0x100], xf[0x1058]; int32_t reg[4][4], konst[4][4]; uint64_t src[8]; };
using Bytes = std::shared_ptr<Record>;
struct Span { Bytes buf; size_t a, b; };
struct PassNote { bool clear = false, within = true; GLuint made = 0; int area = 0; };      // within: nothing was drawn beside what is copied; made: the texture this very pass was copied to, if it stays
struct Recorded {
    ib::Frame f;
    std::vector<PassNote> notes;                   // with ib_reuse: each pass's copy
    bool scene_seen = false;                       // a draw seen by a camera has come
    int reach[4] = {EFB_W, EFB_H, 0, 0};           // the pass's draws so far lie in this
    std::unordered_map<uint32_t, uint32_t> times;  // how often each address was copied to so far
    GxState start;
    std::vector<Span> spans;                       // kept a frame longer: the vertices, for draws made anew (ib::bend)
    std::unordered_map<uint32_t, int> uploads;     // textures uploaded in it: a texture uploaded twice changes on the way
    size_t bytes = 0;                              // vertices in the ring
    bool whole = false;                            // recorded from its first command
    bool scene = false;                            // the game was in a cutscene
};
struct SerialTex { Tex t; uint64_t serial = 0; };
bool ib_want = false, ib_on = false;               // asked for; true from the next frame's start
bool again = false;                                // drawing a record the second time
Recorded ib_now, ib_old;
size_t ib_index = 0;                               // the second time: the next draw
ib::Result ib_res;
ib::Undo ib_undo;
std::vector<GVtx> ib_bent;
float ib_jump = 0;
uint64_t frame_no = 1;                             // the frame being drawn
std::unordered_map<uint32_t, SerialTex> mid_copies, mids;     // the in-between's EFB copies, and its pictures
std::unordered_map<uint32_t, SerialTex> kept;      // each XFB's picture before the one in it now
std::unordered_map<uint32_t, uint64_t> copy_serial, xfb_serial;
std::unordered_map<uint64_t, Clock::time_point> handed;       // frame -> when the game handed it over
GLuint mid_fbo = 0, mid_col = 0, mid_dep = 0;
// Less work for the picture between: what the frame itself made is used again. The option between-reuse, or WIIKIT_IBREUSE, the
// sum of: 1: what is drawn flat before the scene (shadow maps); 2: what is drawn flat and very small after it (glow, light
// rays, the eye's brightness); 4: the same up to a quarter of the picture: blur by distance, which shows: what is blurred then moves
// at the frames' own pace, with a double edge where it moves fast. The scene, and what goes over the whole picture, is drawn halfway as ever. Vulkan only.
int ib_reuse_want = std::getenv("WIIKIT_IBREUSE") ? std::atoi(std::getenv("WIIKIT_IBREUSE")) : 0;
int ib_reuse = 0;                                  // from a frame's start on
uint64_t ib_skip = 0;                              // the second time: passes that are not drawn
size_t ib_pass = 0;                                // and the one it is in
std::unordered_map<uint32_t, GLuint> ib_real;      // addresses whose copy is the frame's own, for now
std::unordered_map<uint64_t, Tex> pass_copies;     // a frame copies to one address again and again: each time to a texture of its own
std::unordered_map<uint32_t, Tex> own_copies;      // efb_copies' own textures, while one of those stands there
uint64_t ib_left_out[2] = {};                      // draws and copies, for the log
GLuint draw_prog = 0;                              // draw()'s last program, and where its vertices went
GLint draw_base = -1;
std::atomic<bool> scene_on{false};                 // video_set_scene: the game's side
bool chunk_scene = false;                          // the chunk being drawn is a cutscene's
Clock::time_point chunk_at;                        // when the chunk being drawn was handed over
bool ib_fast = false;                              // the game flips at every retrace: nothing fits in between

std::atomic<bool> record_closed{false};
void (*record_stop)() = nullptr;
int record_lost = 0;

struct IbStats {
    int retraces, reals, betweens, late, held, ahead, never, back, frames, skips[ib::SKIP_KINDS];
    int solid, exact, similar, camera, left, ortho, ortho_matched, bent, running, running_in, leapt;
    uint64_t verts, verts_matched;
    double drawn_ms;                                   // from the game's handing over to the renderer being done with it
    int drawn_n, split_n;                              // split: its halfway picture was shown first
    double wait_ms, replay_ms, match_ms, gap_ms, gpu_ms[3];
    int waits;
    float turn, jump;
} ibs;

// GPU time by kind (0 the frame, 1 the in-between, 2 presenting), read back a few frames later
struct GpuTimer { GLuint q[2]; int kind; };
std::deque<GpuTimer> gpu_pending;
std::vector<std::pair<GLuint, GLuint>> gpu_free;
struct GpuScope {
    bool on = g_vperf_on && !g_vk && (!g_es || g_gles.timer);
    GpuTimer t{};
    explicit GpuScope(int kind) {
        if (!on) return;
        t.kind = kind;
        if (gpu_free.empty()) glCreateQueries(GL_TIMESTAMP, 2, t.q);
        else { t.q[0] = gpu_free.back().first; t.q[1] = gpu_free.back().second; gpu_free.pop_back(); }
        glQueryCounter(t.q[0], GL_TIMESTAMP);
    }
    ~GpuScope() { if (on) { glQueryCounter(t.q[1], GL_TIMESTAMP); gpu_pending.push_back(t); } }
};
void gpu_collect() {
    if (g_vk) { vkgl_times(ibs.gpu_ms); return; }
    while (gpu_pending.size() > 1) {
        const GpuTimer t = gpu_pending.front();
        GLuint64 ready = 0, a = 0, b = 0;
        glGetQueryObjectui64v(t.q[1], GL_QUERY_RESULT_AVAILABLE, &ready);
        if (!ready) return;
        glGetQueryObjectui64v(t.q[0], GL_QUERY_RESULT, &a);
        glGetQueryObjectui64v(t.q[1], GL_QUERY_RESULT, &b);
        if (b < a || b - a > 1000000000ull) a = b;          // the Adreno's clock jumps now and then
        ibs.gpu_ms[t.kind] += (double)(b - a) / 1e6;
        if (t.kind == 1) ibs.gpu_ms[0] -= (double)(b - a) / 1e6;    // drawn inside the frame's own time
        gpu_free.push_back({t.q[0], t.q[1]});
        gpu_pending.pop_front();
    }
}

// XF memory not yet uploaded, by region: a halfway draw rewrites a few
// matrices and puts them back, and one range over all of it would send
// everything in between each time.
constexpr uint32_t XF_CUT[] = {0, 0x100, 0x400, 0x460, 0x500, 0x600, 0x680, 0x1000, 0x1058};
constexpr int XF_REGIONS = 8;
uint32_t reg_lo[XF_REGIONS], reg_hi[XF_REGIONS];
void xf_touch(uint32_t a, uint32_t n) {
    if (g_vk) {
        if (a < 0x460) vk_mat = true;
        if (a + n > 0x500) vk_rest = true;
        if ((a < 0x1013 && a + n > 0x1009) || a + n > 0x103F) vk_prog = true;         // gx_shader_regs
        if (a <= 0x101A && a + n > 0x101A) vk_ps = true;                             // the fog's range asks for the viewport
        return;
    }
    if (!ib_on) { xf_lo = std::min(xf_lo, a); xf_hi = std::max(xf_hi, a + n); return; }
    uint32_t e = a + n;
    for (int i = 0; i < XF_REGIONS && a < e; ++i) {
        if (a >= XF_CUT[i + 1]) continue;
        uint32_t z = std::min(e, XF_CUT[i + 1]);
        if (reg_lo[i] >= reg_hi[i]) { reg_lo[i] = a; reg_hi[i] = z; }
        else { reg_lo[i] = std::min(reg_lo[i], a); reg_hi[i] = std::max(reg_hi[i], z); }
        a = z;
    }
}
// ES: a tiled GPU keeps every draw of a pass until the pass ends, and a buffer
// rewritten between draws is copied by the driver or splits the pass. So each
// new state goes to a fresh place in a ring mapped once, fenced in quarters as
// the vertices' is, and the draw is pointed at it. Without persistent mapping
// the buffer is rewritten after all.
constexpr size_t UNI_CAP = 32u << 20, UNI_QUARTER = UNI_CAP / 4, ES_XF_BYTES = GLES_XF_WORDS * 4 + 16;
GLuint uni_buf = 0;
uint8_t* uni_ptr = nullptr;
size_t uni_off = 0, uni_q = 0, uni_align = 256;    // uni_q: the quarter being filled (uni_off may stand at its very end)
GLsync uni_fence[4] = {};
bool es_xf_dirty = true;
float es_view[4] = {1, 1, 0, 0};                   // the viewport's fraction of a pixel (gles_shader)
size_t uni_room(size_t n) { return (n + uni_align - 1) / uni_align * uni_align; }
void es_xf_upload() {
    if (xf_lo < xf_hi) { es_xf_dirty = true; xf_lo = 0x1058; xf_hi = 0; }
    for (int i = 0; i < XF_REGIONS; ++i)
        if (reg_lo[i] < reg_hi[i]) { es_xf_dirty = true; reg_lo[i] = reg_hi[i] = 0; }
    if (uni_ptr) {                                 // room for this draw's two blocks, or on to the next quarter
        if (uni_off + uni_room(ES_XF_BYTES) + uni_room(sizeof(PSUniforms)) > (uni_q + 1) * UNI_QUARTER) {
            uni_fence[uni_q] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
            const size_t q = uni_q = (uni_q + 1) % 4;
            uni_off = q * UNI_QUARTER;
            if (uni_fence[q]) {
                glClientWaitSync(uni_fence[q], GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ull);
                glDeleteSync(uni_fence[q]);
                uni_fence[q] = nullptr;
            }
            es_xf_dirty = true;                    // no draw reads a quarter left behind
            ps_valid = false;
        }
    }
    if (!es_xf_dirty) return;
    es_xf_dirty = false;
    uint32_t w[ES_XF_BYTES / 4];
    for (const GlesXfPart& p : GLES_XF) std::memcpy(w + p.at, &xf[p.from], (p.to - p.from) * 4);
    std::memcpy(w + GLES_XF_WORDS, es_view, 16);
    if (!uni_ptr) { glNamedBufferSubData(xf_ubo, 0, sizeof w, w); return; }
    std::memcpy(uni_ptr + uni_off, w, sizeof w);
    glBindBufferRange(GL_UNIFORM_BUFFER, 0, uni_buf, (GLintptr)uni_off, sizeof w);
    uni_off += uni_room(sizeof w);
}
void xf_upload() {
    if (g_vk) return;
    if (g_es) { es_xf_upload(); return; }
    auto send = [](uint32_t lo, uint32_t hi) { glNamedBufferSubData(xf_ubo, lo * 4, (hi - lo) * 4, &xf[lo]); };
    if (xf_lo < xf_hi) { send(xf_lo, xf_hi); xf_lo = 0x1058; xf_hi = 0; }
    if (!ib_on) return;
    for (int i = 0; i < XF_REGIONS; ++i)
        if (reg_lo[i] < reg_hi[i]) { send(reg_lo[i], reg_hi[i]); reg_lo[i] = reg_hi[i] = 0; }
}
void state_save(GxState& s) {
    std::memcpy(s.bp, bp, sizeof bp);
    std::memcpy(s.xf, xf, sizeof xf);
    std::memcpy(s.reg, tev_reg, sizeof tev_reg);
    std::memcpy(s.konst, tev_konst, sizeof tev_konst);
    std::memcpy(s.src, map_src, sizeof map_src);
}
void state_load(const GxState& s) {
    std::memcpy(bp, s.bp, sizeof bp);
    std::memcpy(xf, s.xf, sizeof xf);
    std::memcpy(tev_reg, s.reg, sizeof tev_reg);
    std::memcpy(tev_konst, s.konst, sizeof tev_konst);
    std::memcpy(map_src, s.src, sizeof map_src);
    vk_all();
    xf_touch(0, 0x1058);
}
// The EFB copy a texture unit reads. The second time: the in-between's own;
// one the frame makes later than this read is still the last frame's here.
GLuint efb_copy_name(uint32_t addr) {
    if (again) {
        if (auto r = ib_real.find(addr); r != ib_real.end()) return r->second;
        auto m = mid_copies.find(addr);
        if (m != mid_copies.end() && (m->second.serial == frame_no ||
                                      (m->second.serial == frame_no - 1 && copy_serial[addr] == frame_no)))
            return m->second.t.name;
    }
    auto it = efb_copies.find(addr);
    return it != efb_copies.end() ? it->second.name : 0;
}

int32_t s11(uint32_t v) { return (int32_t)((v & 0x7FF) << 21) >> 21; }
int32_t s10(uint32_t v) { return (int32_t)((v & 0x3FF) << 22) >> 22; }
float fx(uint32_t a) { float f; std::memcpy(&f, &xf[a], 4); return f; }

// ---- GL helpers ---------------------------------------------------------------------------------
bool gl_load() {
    if (g_es) return gles_load();
    bool ok = true;
#define WIIKIT_GL_LOAD(T, n)                                                   \
    n = reinterpret_cast<T>(SDL_GL_GetProcAddress(#n));                        \
    if (!n) { rt_log("video: no %s", #n); ok = false; }
    WIIKIT_GL_FUNCS(WIIKIT_GL_LOAD)
#undef WIIKIT_GL_LOAD
    return ok;
}

// A link in two halves: started, the driver may compile on its own threads
// (GL_KHR_parallel_shader_compile) while the renderer goes on; finished, it
// waits for the driver if it has to.
struct Linking { GLuint p = 0, v = 0, f = 0; };

Linking link_start(const std::string& vs, const std::string& fs) {
    Linking l;
    auto shader = [](GLenum type, const std::string& code) {
        GLuint sh = glCreateShader(type);
        const std::string src = g_es ? gles_shader(code, type == GL_FRAGMENT_SHADER) : code;
        // WIIKIT_SHADERSENT=DIR: every shader as the driver gets it, for another compiler to judge
        static const char* sent = std::getenv("WIIKIT_SHADERSENT");
        static std::atomic<int> k = 0;
        if (sent)
            if (FILE* f = std::fopen((std::string(sent) + "/" + std::to_string(k++) + (type == GL_FRAGMENT_SHADER ? ".frag" : ".vert")).c_str(), "wb")) {
                std::fwrite(src.data(), 1, src.size(), f);
                std::fclose(f);
            }
        const char* c = src.c_str();
        glShaderSource(sh, 1, &c, nullptr);
        glCompileShader(sh);
        return sh;
    };
    l.v = shader(GL_VERTEX_SHADER, vs);
    l.f = shader(GL_FRAGMENT_SHADER, fs);
    l.p = glCreateProgram();
    glAttachShader(l.p, l.v);
    glAttachShader(l.p, l.f);
    glProgramParameteri(l.p, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);   // for the shader cache
    glLinkProgram(l.p);
    return l;
}

GLuint link_finish(Linking& l, const std::string& vs, const std::string& fs) {
    GLint ok = 0;
    for (auto [sh, src] : {std::pair<GLuint, const std::string*>{l.v, &vs}, {l.f, &fs}}) {
        glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[4096];
            glGetShaderInfoLog(sh, sizeof log, nullptr, log);
            rt_log("video: shader does not compile:\n%s\n%s", log, src->c_str());
        }
    }
    glDeleteShader(l.v);
    glDeleteShader(l.f);
    glGetProgramiv(l.p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[4096];
        glGetProgramInfoLog(l.p, sizeof log, nullptr, log);
        rt_log("video: program does not link: %s", log);
        glDeleteProgram(l.p);
        return 0;
    }
    return l.p;
}

GLuint link(const std::string& vs, const std::string& fs) {
    Linking l = link_start(vs, fs);
    return link_finish(l, vs, fs);
}

// The shader cache: each program linked is kept on disk as the driver's
// binary (VideoOptions::shader_cache, EXTRACT_DIR/../shadercache), named by
// a hash of its source and of the driver. The next time the game asks for
// it, it loads in microseconds where a link takes milliseconds: a scene seen
// once no longer stutters the first time it is drawn again. A driver that
// changed gives other names; one that refuses a binary gets the program
// linked anew.
uint64_t source_hash(const std::string& source) {
    static const std::string driver = std::string((const char*)glGetString(GL_RENDERER)) + '\0' +
                                      (const char*)glGetString(GL_VERSION) + '\0' + (g_es ? gles_tag() : "");
    uint64_t h = 0xCBF29CE484222325ull;                                  // FNV-1a
    for (const std::string* s : {&driver, &source})
        for (unsigned char ch : *s) h = (h ^ ch) * 0x100000001B3ull;
    return h;
}

std::string cache_path(uint64_t hash) {
    char name[32];
    std::snprintf(name, sizeof name, "/%016llx.bin", (unsigned long long)hash);
    return opt.shader_cache + name;
}

GLuint load_program(uint64_t hash) {
    if (opt.shader_cache.empty()) return 0;
    FILE* f = std::fopen(cache_path(hash).c_str(), "rb");
    if (!f) return 0;
    std::vector<uint8_t> data;
    uint8_t buf[65536];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) data.insert(data.end(), buf, buf + n);
    std::fclose(f);
    if (data.size() <= 4) return 0;
    GLenum format;
    std::memcpy(&format, data.data(), 4);
    GLuint p = glCreateProgram();
    glProgramBinary(p, format, data.data() + 4, (GLsizei)(data.size() - 4));
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) { glDeleteProgram(p); return 0; }
    return p;
}

thread_local bool on_worker = false;               // the shader list's thread (warm_worker)

void save_program(GLuint p, uint64_t hash) {
    if (opt.shader_cache.empty()) return;
    static std::once_flag made;
    std::call_once(made, [] { std::error_code ec; std::filesystem::create_directories(opt.shader_cache, ec); });
    GLint len = 0;
    glGetProgramiv(p, GL_PROGRAM_BINARY_LENGTH, &len);
    if (len <= 0) return;
    std::vector<uint8_t> data(4 + (size_t)len);
    GLenum format = 0;
    glGetProgramBinary(p, len, nullptr, &format, data.data() + 4);
    std::memcpy(data.data(), &format, 4);
    const std::string to = cache_path(hash), part = to + (on_worker ? ".w" : ".r");      // whole or not at all: two threads write here
    if (FILE* f = std::fopen(part.c_str(), "wb")) {
        const bool all = std::fwrite(data.data(), 1, data.size(), f) == data.size();
        std::error_code ec;
        if (std::fclose(f) == 0 && all) std::filesystem::rename(part, to, ec);
        if (!all || ec) std::filesystem::remove(part, ec);
    }
}

void ensure_tex(Tex& t, int w, int h, int levels, bool packed = false) {
    t.scale = Q;
    if (t.name && t.w == w && t.h == h && t.levels == levels && t.packed == packed) return;
    if (t.name) glDeleteTextures(1, &t.name);
    glCreateTextures(GL_TEXTURE_2D, 1, &t.name);
    glTextureStorage2D(t.name, levels, packed ? VKGL_BC1 : GL_RGBA8, w, h);
    t.w = w; t.h = h; t.levels = levels; t.packed = packed;
}

// ---- a texture pack's pictures (hdtex.h) -----------------------------------------------------------
// A texture keeps its own picture; the pack's is drawn instead once it has been read. At most WIIKIT_HDSEND MB a frame go to the chip
// (8), and at most WIIKIT_HDMB stay there (2048): beyond that the ones not drawn for the longest are given back, and asked for again.
uint64_t hd_frames = 1, hd_held = 0, hd_most = 0, hd_gone = 0;
uint32_t hd_count = 0;
float hd_send_most = 0;
std::deque<HdReady> hd_wait;
void hd_drop(Tex& t) {
    if (t.hd.name) { glDeleteTextures(1, &t.hd.name); hd_held -= t.hd.bytes; --hd_count; }
    t.hd.name = 0; t.hd.bytes = 0; t.hd.asked = false;
}
void hd_upload(uint32_t id, Tex& t) {                      // the game's own changed
    hd_drop(t);
    t.hd.file = hdtex_take(id, ++t.hd.ups);
}
void hd_bind(uint32_t id, Tex& t, GLuint& name, uint32_t mode[2]) {
    t.hd.used = hd_frames;
    if (!t.hd.name) {
        if (!t.hd.asked) { t.hd.asked = true; hdtex_ask(t.hd.file, id, t.hd.ups, t.w, t.h); }
        return;
    }
    name = t.hd.name;
    // The game's nearest level is the pack's level `steps`: what lies between is for coming closer. A texture of one level only is
    // read smaller too, down to the size it had: more would be softer than on the console, nothing would flicker.
    if (t.hd.levels < 2) return;
    const uint32_t last = (uint32_t)(t.hd.levels - 1) * 16;
    if (mode[0] >> 5 & 3) {
        const uint32_t lo = mode[1] & 0xFF, hi = mode[1] >> 8 & 0xFF;
        mode[1] = (mode[1] & ~0xFFFFu) | std::min({hi + (uint32_t)t.hd.steps * 16, last, 255u}) << 8 | (lo ? std::min({lo + (uint32_t)t.hd.steps * 16, last, 255u}) : 0);
    } else if (mode[0] >> 7 & 1) {
        mode[0] |= 2u << 5;
        mode[1] = (mode[1] & ~0xFFFFu) | std::min({(uint32_t)t.hd.steps * 16, last, 255u}) << 8;
    }
}
void hd_frame() {
    static const size_t send = (size_t)(std::getenv("WIIKIT_HDSEND") ? std::max(1, std::atoi(std::getenv("WIIKIT_HDSEND"))) : 8) << 20;
    static const uint64_t room = (uint64_t)(std::getenv("WIIKIT_HDMB") ? std::max(16, std::atoi(std::getenv("WIIKIT_HDMB"))) : 2048) << 20;
    ++hd_frames;
    const auto t0 = Clock::now();
    size_t sent = 0;
    for (HdReady r; sent < send && hdtex_ready(r);) {
        auto it = texs.find(r.id);
        if (it == texs.end() || it->second.hd.ups != r.ups || it->second.hd.name) continue;      // gone, or another picture since
        Tex& t = it->second;
        if (!r.pic) { t.hd.file = -1; continue; }
        const HdPicture& p = *r.pic;
        glCreateTextures(GL_TEXTURE_2D, 1, &t.hd.name);
        glTextureStorage2D(t.hd.name, (GLsizei)p.levels.size(), p.format, p.w, p.h);
        for (size_t l = 0; l < p.levels.size(); ++l)
            glTextureSubImage2D(t.hd.name, (GLint)l, 0, 0, p.levels[l].w, p.levels[l].h, GL_RGBA, GL_UNSIGNED_BYTE, p.file.data() + p.levels[l].at);
        t.hd.levels = (int)p.levels.size();
        t.hd.steps = 0;
        while (t.w << (t.hd.steps + 1) <= p.w) ++t.hd.steps;
        t.hd.bytes = p.bytes;
        t.hd.used = hd_frames;
        hd_held += p.bytes; hd_most = std::max(hd_most, hd_held); ++hd_count;
        sent += p.bytes;
        vk_tex = true;
    }
    if (sent) {
        const float ms = std::chrono::duration<float, std::milli>(Clock::now() - t0).count();
        hd_send_most = std::max(hd_send_most, ms);
        if (sent >= 4u << 20) rt_note("hd textures: %.1f MB to the chip in a frame, %.1f ms", (double)sent / 1048576.0, ms);
    }
    if (hd_held > room && hd_frames % 16 == 0) {
        std::vector<std::pair<uint64_t, uint32_t>> old;
        for (auto& [id, t] : texs) if (t.hd.name && hd_frames - t.hd.used > 120) old.push_back({t.hd.used, id});
        std::sort(old.begin(), old.end());
        for (auto& [u, id] : old) { if (hd_held <= room - room / 8) break; hd_drop(texs[id]); ++hd_gone; }
        vk_tex = true;
    }
    if (hd_frames % 600 == 0)
        rt_log("hd textures: %s; on the chip %u, %.0f MB (most %.0f), given back %llu; longest sending %.1f ms", hdtex_report().c_str(), hd_count, (double)hd_held / 1048576.0,
               (double)hd_most / 1048576.0, (unsigned long long)hd_gone, hd_send_most);
}

uint64_t gl_errors = 0;
void APIENTRY gl_debug(GLenum, GLenum type, GLuint, GLenum severity, GLsizei, const GLchar* msg, const void*) {
    if (severity == GL_DEBUG_SEVERITY_NOTIFICATION) return;
    if (type == GL_DEBUG_TYPE_ERROR) ++gl_errors;
    rt_log("gl: %s%s", type == GL_DEBUG_TYPE_ERROR ? "error: " : "", msg);
}

// ---- the EFB copy pass --------------------------------------------------------------------------
const char* FULLSCREEN_VS = R"(#version 450 core
void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";

// what a copy to each texture copy format (Dolphin's EFBCopyFormat numbering)
// reads back as when the game samples it
const char* COPY_FS = R"(#version 450 core
layout(binding = 0) uniform sampler2D efb_color;
layout(binding = 1) uniform sampler2D efb_depth;
uniform ivec4 u_rect;   // source x, y (EFB pixels at scale), half size, -
uniform ivec4 u_mode;   // format, from depth, intensity, EFB has alpha
out vec4 o;
vec4 src(ivec2 p) {
    if (u_mode.y != 0) {
        uint z = uint(clamp(texelFetch(efb_depth, p, 0).r, 0.0, 1.0) * 16777215.0);
        return vec4(float(z >> 16), float((z >> 8) & 255u), float(z & 255u), 255.0) / 255.0;
    }
    vec4 c = texelFetch(efb_color, p, 0);
    if (u_mode.w == 0) c.a = 1.0;
    return c;
}
float q(float v, float n) { return floor(v * n + 0.5) / n; }
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    vec4 c;
    if (u_rect.z != 0) {
        ivec2 s = u_rect.xy + p * 2;
        c = (src(s) + src(s + ivec2(1, 0)) + src(s + ivec2(0, 1)) + src(s + ivec2(1, 1))) * 0.25;
    } else {
        c = src(u_rect.xy + p);
    }
    float i = (u_mode.z != 0 && u_mode.y == 0) ? clamp(0.257 * c.r + 0.504 * c.g + 0.098 * c.b + 16.0 / 255.0, 0.0, 1.0) : c.r;
    switch (u_mode.x) {
    case 0: o = vec4(q(i, 15.0)); break;                                  // R4 / Z4
    case 1: case 8: o = vec4(i); break;                                   // R8 / Z8
    case 2: o = vec4(vec3(q(i, 15.0)), q(c.a, 15.0)); break;              // RA4
    case 3: o = u_mode.y != 0 ? vec4(c.ggg, c.r) : vec4(vec3(i), c.a); break;   // RA8 / Z16
    case 4: o = vec4(q(c.r, 31.0), q(c.g, 63.0), q(c.b, 31.0), 1.0); break;
    case 5: o = c.a >= 0.875 ? vec4(q(c.r, 31.0), q(c.g, 31.0), q(c.b, 31.0), 1.0)
                             : vec4(q(c.r, 15.0), q(c.g, 15.0), q(c.b, 15.0), q(c.a, 7.0)); break;
    case 7: o = vec4(c.a); break;                                         // A8
    case 9: o = vec4(c.g); break;                                         // G8 / Z8M
    case 10: o = vec4(c.b); break;                                        // B8 / Z8L
    // RG8 and GB8 are two channels in an IA8-shaped texture: the second
    // channel first in memory, so it is the alpha (read as IA8: RG8 is
    // I = R, A = G; GB8 is I = G, A = B). A colour-grading pass reads G as
    // the intensity and B as the alpha of a GB8 copy, as Dolphin encodes it.
    case 11: o = vec4(c.rrr, c.g); break;                                 // RG8
    case 12: o = u_mode.y != 0 ? vec4(c.bbb, c.g) : vec4(c.ggg, c.b); break;   // Z16L / GB8
    default: o = c; break;                                                // RGBA8 / Z24X8
    }
}
)";

// ---- register side effects ----------------------------------------------------------------------
VkglPass look_ahead();
bool copy_unread(uint32_t dest);
void efb_clear(int x, int y, int w, int h) {
    bool has_alpha = (bp[0x43] & 7) == 1;
    bool cu = bp[0x41] >> 3 & 1, au = bp[0x41] >> 4 & 1, zu = bp[0x40] >> 4 & 1;
    if (!cu && !au && !zu) return;
    glBindFramebuffer(GL_FRAMEBUFFER, efb_fbo);
    glEnable(GL_SCISSOR_TEST);
    glScissor(px(x), px(y), px(x + w) - px(x), px(y + h) - px(y));
    glColorMask(cu, cu, cu, au || !has_alpha);
    glDepthMask(zu);
    if (g_vk && (cu || au) && !(cu && (au || !has_alpha))) {     // drawn then: what follows goes into the same pass
        VkglPass c = look_ahead();
        if (c.x1 <= c.x0) c.x0 = px(x), c.y0 = px(y), c.x1 = px(x + w), c.y1 = px(y + h);
        else c.x0 = std::min(c.x0, px(x)), c.y0 = std::min(c.y0, px(y)), c.x1 = std::max(c.x1, px(x + w)), c.y1 = std::max(c.y1, px(y + h));
        vkgl_expect(c);
    }
    float a = (bp[0x4F] >> 8 & 255) / 255.0f, r = (bp[0x4F] & 255) / 255.0f;
    float g = (bp[0x50] >> 8 & 255) / 255.0f, b = (bp[0x50] & 255) / 255.0f;
    glClearColor(r, g, b, has_alpha ? a : 1.0f);
    glClearDepth((bp[0x51] & 0xFFFFFF) / 16777215.0);
    glClear((cu || au ? GL_COLOR_BUFFER_BIT : 0) | (zu ? GL_DEPTH_BUFFER_BIT : 0));
}

// WIIKIT_EFBDUMP=N: the EFB as PNGs during frame N (counted in XFB copies):
// before each EFB copy, and every WIIKIT_EFBDUMP_EVERY draws (debugging)
long efb_dump_frame = std::getenv("WIIKIT_EFBDUMP") ? std::atol(std::getenv("WIIKIT_EFBDUMP")) : -1;
const char* const fade_wish = std::getenv("WIIKIT_CAPTURE_FADE");
bool fade_dark = false;                                  // a draw of depth alone came before in this frame
uint32_t fade_verts = 0;                                 // drawn in this frame on an equal depth after such a one
long efb_dump_every = std::getenv("WIIKIT_EFBDUMP_EVERY") ? std::atol(std::getenv("WIIKIT_EFBDUMP_EVERY")) : 0;
bool efb_dumping() { return (long)cnt.frames == efb_dump_frame; }
// WIIKIT_DRAWSHOW=N,N,...: those draws of that frame in full in the log, and the EFB before (a) and after them (b)
bool show_draw(uint64_t n) {
    static const std::string want = std::getenv("WIIKIT_DRAWSHOW") ? "," + std::string(std::getenv("WIIKIT_DRAWSHOW")) + "," : "";
    return !want.empty() && want.find("," + std::to_string(n) + ",") != std::string::npos;
}
void efb_dump(const char* tag) {
    static int k = 0;
    std::vector<uint8_t> pic((size_t)px(EFB_W) * px(EFB_H) * 4);   // top row first, as the EFB is kept
    glGetTextureImage(efb_col, 0, GL_RGBA, GL_UNSIGNED_BYTE, (GLsizei)pic.size(), pic.data());
    char name[160];
    std::snprintf(name, sizeof name, "efb_%ld_%04d_%s.png", efb_dump_frame, k++, tag);
    write_png(name, px(EFB_W), px(EFB_H), pic.data());
}

// from the EFB through COPY_FS into a texture of tw x th; the copy framebuffer stays bound
void copy_pass(GLuint to, int tw, int th, int x, int y, bool half, int fmt, bool depth, int intensity, bool has_alpha, float step = 0) {
    if (g_vk) { vkgl_copy(efb_fbo, to, tw, th, x, y, half, fmt, depth, intensity, has_alpha, step); return; }
    glNamedFramebufferTexture(copy_fbo, GL_COLOR_ATTACHMENT0, to, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, copy_fbo);
    glViewport(0, 0, tw, th);
    glDisable(GL_BLEND);
    glDisable(GL_COLOR_LOGIC_OP);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glColorMask(1, 1, 1, 1);
    glUseProgram(copy_prog);
    glProgramUniform4i(copy_prog, copy_rect_loc, x, y, half, 0);
    glProgramUniform4i(copy_prog, copy_mode_loc, fmt, depth, intensity, has_alpha);
    glBindTextureUnit(0, efb_col);
    glBindTextureUnit(1, efb_dep);
    glBindSampler(0, 0);
    glBindSampler(1, 0);
    use_vao(empty_vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

const int pass_log = std::getenv("WIIKIT_PASSLOG") ? std::atoi(std::getenv("WIIKIT_PASSLOG")) : -1;
void (*replay_read)() = nullptr;                                 // WIIKIT_REPLAY_READ=1 (replay)

// Glow and blur at the console's own size: those passes draw into a corner of the EFB, copy it, and draw that again, and nothing
// of them is ever sharp. They get a small EFB of their own, the picture's stays as it was. The option small-effects, or
// WIIKIT_SMALLFX, the sum of: 1: copies of up to 160 x 112 (glow, light rays, the eye's brightness); 2: up to 320 x 224 (blur by
// distance). Vulkan only.
const uint8_t *ahead = nullptr, *ahead_end = nullptr;                 // the rest of the record, from the command being drawn: look_ahead
uint32_t used_maps(const uint32_t* bp = ::bp);
int small_fx_want = std::getenv("WIIKIT_SMALLFX") ? std::atoi(std::getenv("WIIKIT_SMALLFX")) : 0;
int small_fx = 0;                                  // from a frame's start on
bool small_on = false;                             // in such a pass
bool scene_drawn = false;                          // this picture has had a draw seen by a camera
int small_full = 0;                                // the picture's own Q meanwhile
GLuint small_fbo = 0, small_col = 0, small_dep = 0;
void make_efb(GLuint& fbo, GLuint& col, GLuint& dep);
void small_turn(bool on) {
    if (on == small_on) return;
    small_on = on;
    if (on) { small_full = Q; Q = 4; if (!small_fbo) make_efb(small_fbo, small_col, small_dep); }
    else Q = small_full;
    std::swap(efb_fbo, small_fbo); std::swap(efb_col, small_col); std::swap(efb_dep, small_dep);
    vk_all();
}
// ---- the second screen (video.h). Each marked part is drawn into an EFB of its own, made empty at its first draw of a frame, 1: left,
// 2: right; at the frame's end what they hold is put together, below_put. The pictures between have no part in it: it changes at the game's own pace.
struct Below { GLuint fbo = 0, col = 0, dep = 0; int q = 0; uint64_t frame = 0; float box[4] = {}; bool large = false; } below_part[2];     // box: what the frame has drawn, in the console's pixels
std::atomic<bool> below_want{std::getenv("WIIKIT_BELOW") != nullptr}, below_there{false};
bool below_on = false;                             // from a frame's start on
int below_at = 0;                                  // the part being drawn; 0: the picture itself
int below_copies = 0;                              // since the mark was written
int below_mark(uint32_t m) { return !below_on || (m & 8 && below_copies < 2) ? 0 : (int)(m & 3) % 3; }        // where what is drawn now goes
#ifdef __ANDROID__
ANativeWindow* below_win = nullptr;                // in use by the renderer
std::mutex below_mx;
struct { ANativeWindow* w = nullptr; int width = 0, height = 0; bool news = false; } below_given;      // by the app, taken up in below_window
#else
SDL_Window* below_win = nullptr;
#endif
int below_w = 0, below_h = 0;
Tex below_tex[2];
int below_n = 0;                                   // pictures put together so far
constexpr float BELOW_DARK = 0.03f;
// the game's hints about buttons, for a controller on the touch screen (video_prompts)
const bool prompt_tell = std::getenv("WIIKIT_TOUCHTEST") != nullptr;    // a test: as if it were there
std::atomic<bool> touch_there{prompt_tell};
std::atomic<uint64_t> prompt_seek{0}, prompt_act{0}, prompt_frame{0};                    // the last frame it was drawn in, for act * 32 + its field + 1
void below_turn(int part) {
    if (part == below_at) return;
    auto swap = [](int k) { Below& b = below_part[k - 1]; std::swap(efb_fbo, b.fbo); std::swap(efb_col, b.col); std::swap(efb_dep, b.dep); };
    if (below_at) swap(below_at);
    below_at = part;
    vk_all();
    if (!part) return;
    small_turn(false);
    Below& b = below_part[part - 1];
    if (b.q != Q) {
        if (b.fbo) { glDeleteFramebuffers(1, &b.fbo); glDeleteTextures(1, &b.col); glDeleteTextures(1, &b.dep); }
        make_efb(b.fbo, b.col, b.dep);
        b.q = Q; b.frame = 0;
    }
    swap(part);
    if (b.frame == frame_no) return;
    b.frame = frame_no;
    b.box[0] = EFB_W; b.box[1] = EFB_H; b.box[2] = b.box[3] = 0;
    b.large = false;
    glBindFramebuffer(GL_FRAMEBUFFER, efb_fbo);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(1, 1, 1, 1);
    glDepthMask(GL_TRUE);
    glClearColor(BELOW_DARK, BELOW_DARK, BELOW_DARK, 1);
    glClearDepth(1.0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}
void below_put(int w, int h);

// Whether the pass that comes, from `ahead` on, is such a one; reads: does it read the copy at this address?
bool small_next(uint32_t dest, bool* reads = nullptr) {
    auto rd = [](const uint8_t*& p, auto v) { std::memcpy(&v, p, sizeof v); p += sizeof v; return v; };
    uint32_t r[0x100], flat = xf[0x1026], bound = 0;
    std::memcpy(r, bp, sizeof r);
    for (int m = 0; m < 8; ++m) bound |= (uint32_t)(map_src[m] == (1ull << 32 | dest)) << m;
    int x0 = EFB_W, y0 = EFB_H, x1 = 0, y1 = 0, draws = 0;
    for (const uint8_t* p = ahead; p < ahead_end;) {
        switch (*p++) {
        case VC_BP: {
            const uint32_t w = rd(p, uint32_t{}), v = w & 0xFFFFFF;
            r[w >> 24] = v;
            if (w >> 24 != 0x52) break;
            const int x = (int)(r[0x49] & 0x3FF), y = (int)(r[0x49] >> 10 & 0x3FF), cw = (int)(r[0x4A] & 0x3FF) + 1, ch = (int)(r[0x4A] >> 10 & 0x3FF) + 1;
            const int area = v >> 9 & 1 ? ((cw + 1) / 2) * ((ch + 1) / 2) : cw * ch;
            return draws && !(v >> 14 & 1) && (r[0x43] & 7) != 3 && x0 >= x && y0 >= y && x1 <= x + cw && y1 <= y + ch && cw * ch <= 320 * 224 && (area <= 160 * 112 ? small_fx & 1 : small_fx & 2);
        }
        case VC_XF: {
            const uint32_t a = rd(p, uint16_t{}), n = rd(p, uint16_t{});
            if (a <= 0x1026 && a + n > 0x1026) std::memcpy(&flat, p + (0x1026 - a) * 4, 4);
            p += 4u * n;
            break;
        }
        case VC_DRAW: {
            uint32_t pieces, n = 0;
            const uint8_t prim = *p;
            std::memcpy(&pieces, p + 2, 4);
            p += VTX_HEAD - 1;
            for (uint32_t i = 0, k; i < pieces && n <= 16; ++i) { std::memcpy(&k, p + 4 * (size_t)i, 4); n += k; }
            p += 4 * (size_t)pieces;
            if (!flat || n > 16 || prim >= 0xA8) return false;
            if (!draws++ && (n != 4 || r[0x41] & 1)) return false;            // the first one paints over whatever is there
            const int ox = s10(r[0x59]) * 2, oy = s10(r[0x59] >> 10) * 2;
            x0 = std::min(x0, (int)(r[0x20] >> 12 & 0x7FF) - ox); y0 = std::min(y0, (int)(r[0x20] & 0x7FF) - oy);
            x1 = std::max(x1, (int)(r[0x21] >> 12 & 0x7FF) - ox + 1); y1 = std::max(y1, (int)(r[0x21] & 0x7FF) - oy + 1);
            if (reads && bound & used_maps(r)) *reads = true;
            break;
        }
        case VC_TEXUP: bound &= ~(1u << rd(p, uint8_t{})); p += TEX_HEAD - 2 + 8; break;
        case VC_TEXBIND: bound &= ~(1u << rd(p, uint8_t{})); p += 4; break;
        case VC_TEXEFB: { const uint32_t m = rd(p, uint8_t{}); bound = (bound & ~(1u << m)) | (uint32_t)(rd(p, uint32_t{}) == dest) << m; break; }
        case VC_TEXDROP: p += 4; break;
        case VC_DRAWDONE: break;
        default: return false;
        }
    }
    return false;
}

// Where the frame's copy to this address goes: with ib_reuse, those that the picture between may use again have a texture for
// each time, which efb_copies then names; its own waits in own_copies.
std::unordered_set<uint32_t> copy_lent;            // addresses where that is so
Tex& copy_place(uint32_t dest, bool small, int w, int h) {
    Tex& t = efb_copies[dest];
    const bool stays = ib_reuse && ib_on && (!ib_now.scene_seen || small);
    if (!stays) {
        if (copy_lent.erase(dest)) { t = own_copies[dest]; own_copies.erase(dest); }
        return t;
    }
    if (copy_lent.insert(dest).second) own_copies[dest] = t;
    Tex& o = pass_copies[(uint64_t)dest << 32 | ib_now.times[dest]++];
    ensure_tex(o, w, h, 1);
    return t = o;
}

// ---- what a light sees (video_light_view): the last few, told by the game's thread, drawn a picture or two later
std::atomic<uint64_t> light_view[8]; std::atomic<uint32_t> light_views{0};
bool light_sees() {
    const float x = fx(0x1020), y = fx(0x1022);
    for (auto& l : light_view) { const uint64_t v = l.load(std::memory_order_relaxed); float a, b; const uint32_t lo = (uint32_t)v, hi = (uint32_t)(v >> 32); std::memcpy(&a, &lo, 4); std::memcpy(&b, &hi, 4); if (v && std::fabs(x - a) <= 1e-4f * std::fabs(a) && std::fabs(y - b) <= 1e-4f * std::fabs(b)) return true; }
    static std::set<int> told;
    if (y > 0 && told.size() < 40 && told.insert((int)(x * 20000)).second) rt_log("wide: a flat view counted upwards, x %.6f y %.6f, taken for a sign", x, y);
    return false;
}

// ---- the tests' pictures (VIDEO_SHOT_MARK)
std::string shot_dir, shot_list;
void shot_moved(float aside, float squeeze, size_t vsz, uint32_t n, const uint8_t* from) {
    float x0 = 9, x1 = -9, y0 = 9, y1 = -9;
    for (uint32_t i = 0; i < n; ++i) {
        const float* q = (const float*)(from + i * vsz);
        const float x = (fx(0) * q[0] + fx(1) * q[1] + fx(2) * q[2] + fx(3)) * fx(0x1020) + fx(0x1021), y = (fx(4) * q[0] + fx(5) * q[1] + fx(6) * q[2] + fx(7)) * fx(0x1022) + fx(0x1023);
        x0 = std::min(x0, x); x1 = std::max(x1, x); y0 = std::min(y0, y); y1 = std::max(y1, y);
    }
    char b[160];
    std::snprintf(b, sizeof b, "%.4f %.4f %.4f %.4f %.4f %.4f\n", (x0 + 1) / 2, (1 - y1) / 2, (x1 + 1) / 2, (1 - y0) / 2, (x0 * squeeze + aside + 1) / 2, (x1 * squeeze + aside + 1) / 2);
    shot_list += b;
}
void shot(const Tex& t) {
    const uint32_t k = bp[VIDEO_SHOT_MARK];
    bp[VIDEO_SHOT_MARK] = 0;
    std::string list; list.swap(shot_list);
    if (shot_dir.empty() || !t.name) return;
    std::vector<uint8_t> p((size_t)t.w * t.h * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glGetTextureImage(t.name, 0, GL_RGBA, GL_UNSIGNED_BYTE, (GLsizei)p.size(), p.data());
    for (size_t i = 3; i < p.size(); i += 4) p[i] = 255;
    char name[40];
    std::snprintf(name, sizeof name, "/%06u", k);
    write_png(shot_dir + name + ".png", t.w, t.h, p.data());
    if (FILE* f = std::fopen((shot_dir + name + ".txt").c_str(), "wb")) { std::fputs(list.c_str(), f); std::fclose(f); }
}
void efb_copy(uint32_t v) {
    if (replay_read && !again) replay_read();
    if (below_at) below_turn(0);
    ++below_copies;
    int x = (int)(bp[0x49] & 0x3FF), y = (int)(bp[0x49] >> 10 & 0x3FF);
    int w = (int)(bp[0x4A] & 0x3FF) + 1, h = (int)(bp[0x4A] >> 10 & 0x3FF) + 1;
    uint32_t dest = (bp[0x4B] & 0xFFFFFF) << 5;
    if (pass_log == (int)frame_no && !again)
        rt_log("passlog COPY: %06X to %s, from %d,%d %dx%d half %u fmt %u z %d intensity %u clear %u", dest, v >> 14 & 1 ? "the screen" : "a texture", x, y, w, h, v >> 9 & 1, v >> 3 & 15, (bp[0x43] & 7) == 3, v >> 15 & 1, v >> 11 & 1);
    glDisable(GL_SCISSOR_TEST);
    if (efb_dumping()) {
        char tag[64];
        std::snprintf(tag, sizeof tag, "copy_%06X_%d_%d_%dx%d", v, x, y, w, h);
        efb_dump(tag);
    }
    if (v >> 14 & 1) {                                           // to the XFB
        Tex& t = again ? mids[dest].t : xfbs[dest];
        if (ib_on && !again) {                                   // its last picture may be shown yet: picture()
            SerialTex& k = kept[dest];
            std::swap(t, k.t);
            k.serial = xfb_serial[dest];
        }
        ensure_tex(t, px(w), px(h), 1);
        glNamedFramebufferTexture(copy_fbo, GL_COLOR_ATTACHMENT0, t.name, 0);
        glBlitNamedFramebuffer(efb_fbo, copy_fbo, px(x), px(y), px(x + w), px(y + h), 0, 0, px(w), px(h),
                               GL_COLOR_BUFFER_BIT, GL_NEAREST);
        if (again) mids[dest].serial = frame_no;
        else {
            if (below_on) below_put(w, h);
            if (bp[VIDEO_SHOT_MARK]) shot(t);
            last_xfb = dest;
            xfb_serial[dest] = frame_no;
            handed[frame_no] = chunk_at;
            slow_frame();
            ibs.drawn_ms += std::chrono::duration<double, std::milli>(Clock::now() - chunk_at).count();
            ++ibs.drawn_n;
            ++cnt.frames;
        }
    } else {                                                     // to a texture
        bool half = v >> 9 & 1;
        int tw = half ? (w + 1) / 2 : w, th = half ? (h + 1) / 2 : h;
        uint32_t tpf = v >> 3 & 15, fmt = tpf / 2 + (tpf & 1) * 8;
        const bool left = again && ib_pass < 64 && ib_skip >> ib_pass & 1;
        if (left) { mid_copies[dest].serial = 0; ib_real[dest] = ib_now.notes[ib_pass].made; ++ib_left_out[1]; }
        float step = 0;                                          // a small copy of the large picture, for those passes alone
        if (small_fx && scene_drawn && !small_on && !left && half && (bp[0x43] & 7) != 3) {
            bool reads = false;
            if (small_next(dest, &reads) && reads) { step = 2 * (float)Q / 4; if (step <= 2) step = 0; }
        }
        const int to_w = step > 0 ? tw : std::max(1, px(tw)), to_h = step > 0 ? th : std::max(1, px(th));
        Tex& t = again ? mid_copies[dest].t : copy_place(dest, tw * th <= 320 * 224, to_w, to_h);
        if (left) goto copied;
        if (again) { mid_copies[dest].serial = frame_no; ib_real.erase(dest); }
        else copy_serial[dest] = frame_no;
        ensure_tex(t, to_w, to_h, 1);
        if (step > 0) t.scale = 4;                                // its real size: what a quick save reads back
        if (g_vk && vk_lean && copy_unread(dest)) ++vk_unread;
        else copy_pass(t.name, t.w, t.h, px(x), px(y), half, (int)fmt, (bp[0x43] & 7) == 3, (int)(v >> 15 & 1),
                  (bp[0x43] & 7) == 1, step);
    copied:;
    }
    vk_tex = true;                                               // an address may name another texture now
    if (v >> 11 & 1) efb_clear(x, y, w, h);
    if (small_fx) small_turn(scene_drawn && !(v >> 14 & 1) && small_next(0));
    if (v >> 14 & 1) scene_drawn = false;
    if (ib_on && !again) {
        ib_now.f.to_texture.push_back(!(v >> 14 & 1));
        ib_now.f.copied.push_back(dest);
        if (ib_reuse) {
            int* r = ib_now.reach;
            ib_now.notes.push_back({(v >> 11 & 1) != 0, r[0] >= x && r[1] >= y && r[2] <= x + w && r[3] <= y + h, v >> 14 & 1 || !copy_lent.count(dest) ? 0 : efb_copies[dest].name,
                                    v >> 9 & 1 ? ((w + 1) / 2) * ((h + 1) / 2) : w * h});
            r[0] = EFB_W; r[1] = EFB_H; r[2] = r[3] = 0;
        }
    }
    if (again) ++ib_pass;
}

void bp_set(uint32_t v) {
    uint32_t reg = v >> 24, val = v & 0xFFFFFF;
    if (g_vk && (bp[reg] != val || (reg >= 0xE0 && reg < 0xE8))) {
        vk_ps = true;
        vk_prog |= reg == 0 || (reg >= 0x10 && reg < 0x30) || reg == 0x42 || (reg >= 0xC0 && reg < 0xE0) || reg == 0xE8 || reg == 0xF1 || reg == 0xF3 || (reg >= 0xF6 && reg < 0xFE);
        vk_tex |= reg == 0 || (reg >= 0x27 && reg < 0x30) || (reg >= 0x80 && reg < 0xC0);
    }
    bp[reg] = val;
    if (reg >= 0xE0 && reg < 0xE8) {                             // TEV colour and konst registers
        int32_t* r = (val >> 23 & 1) ? tev_konst[(reg - 0xE0) / 2] : tev_reg[(reg - 0xE0) / 2];
        if (!(reg & 1)) { r[0] = s11(val); r[3] = s11(val >> 12); }   // RA
        else { r[2] = s11(val); r[1] = s11(val >> 12); }              // BG
    }
    if (reg == 0x52) efb_copy(val);
    else if (reg == VIDEO_BELOW_MARK) below_copies = 0;
}

// ---- the shader list ----------------------------------------------------------------------------
// A link costs 25-200 ms on a desktop driver (The Last Story: 183 in a
// quarter of an hour of play, each one a stall where something came into
// view). The cache keeps them for the next time, but only on that machine and
// that driver, and a change to the generator (fog) makes them new again. The
// list keeps what is the game's own: for each program, the registers that
// shape it (gx_shader_regs), one line of "b00=... x1009=... v=..." in hex.
// At the start, the list's programs that the cache lacks are generated again
// with today's generator and linked in the background, the driver compiling
// on its own threads (GL_KHR_parallel_shader_compile), a few at a time;
// a draw that needs one before it is ready waits only for what is left.
struct Warm { std::string vs, fs; uint64_t hash; Linking l; bool started = false; };
std::unordered_map<std::string, Warm> warming;     // by source: listed, not linked yet
std::deque<std::string> warm_order;                // sources to start, in the list's order
std::unordered_set<uint64_t> listed;               // sources (source_hash) already in a list
std::mutex listed_mx;                              // the worker fills it while the game runs
std::atomic<bool> lists_read{true};
std::vector<std::pair<uint64_t, std::string>> list_later;   // used before the worker had read the lists
int warm_running = 0, warm_total = 0, warm_done = 0;
Clock::time_point warm_t0;

std::string list_line(const GxShaderReg* r, int n) {
    std::string line;
    char buf[24];
    for (int i = 0; i < n; ++i) {
        if (r[i].space == 'v') std::snprintf(buf, sizeof buf, "%sv=%X", i ? " " : "", r[i].value);
        else std::snprintf(buf, sizeof buf, "%s%c%02X=%X", i ? " " : "", r[i].space, r[i].addr, r[i].value);
        line += buf;
    }
    return line;
}

// the code a list line gives, on registers that are zero but for its own
bool list_source(const std::string& line, std::string& vs, std::string& fs) {
    static thread_local uint32_t lbp[0x100], lxf[0x1058];
    std::memset(lbp, 0, sizeof lbp);
    std::memset(lxf, 0, sizeof lxf);
    uint8_t vflags = 0;
    const char* p = line.c_str();
    int n = 0;
    while (*p) {
        while (*p == ' ') ++p;
        if (!*p) break;
        char space = *p++;
        unsigned addr = 0, value = 0;
        int used = 0;
        if (space == 'v' ? std::sscanf(p, "=%x%n", &value, &used) != 1
                         : std::sscanf(p, "%x=%x%n", &addr, &value, &used) != 2) return false;
        p += used;
        if (space == 'b' && addr < 0x100) lbp[addr] = value;
        else if (space == 'x' && addr >= 0x1000 && addr < 0x1058) lxf[addr] = value;
        else if (space == 'v') vflags = (uint8_t)value;
        else return false;
        ++n;
    }
    if (!n) return false;
    gx_shader_gen(lbp, lxf, vflags, vs, fs);
    return true;
}

// a program the game uses for the first time in this run, into the list
void list_write(uint64_t hash, const std::string& line) {
    {
        std::lock_guard<std::mutex> lk(listed_mx);
        if (!listed.insert(hash).second) return;
    }
    if (FILE* f = std::fopen(opt.shader_list.c_str(), "ab")) {
        std::fprintf(f, "%s\n", line.c_str());
        std::fclose(f);
    }
}
void list_add(uint8_t vflags, const std::string& source, uint64_t hash) {
    if (opt.shader_list.empty()) return;
    {
        std::lock_guard<std::mutex> lk(listed_mx);
        if (listed.count(hash)) return;
    }
    GxShaderReg r[GX_SHADER_REGS_MAX];
    std::string line = list_line(r, gx_shader_regs(bp, xf, vflags, r)), vs, fs;
    // the line must give this code back, or it is no use
    if (!list_source(line, vs, fs) || vs + '\0' + fs != source) {
        static bool told = false;
        if (!told) { told = true; rt_log("video: shader list: a program its registers do not give back (not listed)"); }
        return;
    }
    if (lists_read) list_write(hash, line);
    else list_later.emplace_back(hash, line);
}

// On OpenGL ES the list is linked by a thread of its own, with a context of
// its own that shares nothing: it only fills the cache, where a draw's
// program is looked for anyway (load_program). GL_KHR_parallel_shader_compile
// is not everywhere, and with thousands of programs the sources waiting for
// it take a hundred megabytes; here only the lines wait. The lists' order is
// the game's, so what comes first is ready first. EGL is ES's window system
// wherever the port runs with it; without EGL (a desktop driver's ES) the way
// below is used. WIIKIT_GLES_WITHOUT=worker leaves it out.
std::vector<std::string> list_lines(const std::string& path) {
    std::vector<std::string> out;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return out;
    std::string text;
    char buf[65536];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) text.append(buf, n);
    std::fclose(f);
    for (size_t at = 0; at < text.size();) {
        size_t end = std::min(text.find('\n', at), text.size());
        std::string line = text.substr(at, end - at);
        at = end + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty() && line[0] != '#') out.push_back(std::move(line));
    }
    return out;
}

struct Egl {                                       // the few calls it takes, by EGL's own numbers
    using Ptr = void*;
    using Int = int32_t;
    using ChooseConfig = unsigned(APIENTRY*)(Ptr, const Int*, Ptr*, Int, Int*);
    using CreateContext = Ptr(APIENTRY*)(Ptr, Ptr, Ptr, const Int*);
    using CreatePbuffer = Ptr(APIENTRY*)(Ptr, Ptr, const Int*);
    using MakeCurrent = unsigned(APIENTRY*)(Ptr, Ptr, Ptr, Ptr);
    using Destroy = unsigned(APIENTRY*)(Ptr, Ptr);
    using GetError = Int(APIENTRY*)();
    using ReleaseThread = unsigned(APIENTRY*)();
    Ptr display = nullptr, context = nullptr, surface = nullptr;
    MakeCurrent make = nullptr;
    Destroy drop_context = nullptr, drop_surface = nullptr;
    ReleaseThread release = nullptr;
    // on the renderer's thread: a context like its own, not current anywhere
    bool open() {
        display = SDL_EGL_GetCurrentDisplay();
        if (!display) return false;
        auto get = [](const char* n) { return SDL_EGL_GetProcAddress(n); };
        auto choose = reinterpret_cast<ChooseConfig>(get("eglChooseConfig"));
        auto create = reinterpret_cast<CreateContext>(get("eglCreateContext"));
        auto pbuffer = reinterpret_cast<CreatePbuffer>(get("eglCreatePbufferSurface"));
        auto error = reinterpret_cast<GetError>(get("eglGetError"));
        make = reinterpret_cast<MakeCurrent>(get("eglMakeCurrent"));
        drop_context = reinterpret_cast<Destroy>(get("eglDestroyContext"));
        drop_surface = reinterpret_cast<Destroy>(get("eglDestroySurface"));
        release = reinterpret_cast<ReleaseThread>(get("eglReleaseThread"));
        if (!choose || !create || !pbuffer || !make || !drop_context || !drop_surface || !release) return false;
        const Int want[] = {0x3033 /*SURFACE_TYPE*/, 1 /*PBUFFER*/, 0x3040 /*RENDERABLE_TYPE*/, 0x40 /*ES3*/,
                            0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3038 /*NONE*/};
        Ptr config = nullptr;
        Int n = 0;
        if (!choose(display, want, &config, 1, &n) || n < 1) return false;
        GLint major = 3, minor = 1;
        glGetIntegerv(GL_MAJOR_VERSION, &major);
        glGetIntegerv(GL_MINOR_VERSION, &minor);
        const Int as[] = {0x3098 /*MAJOR*/, major, 0x30FB /*MINOR*/, minor, 0x3038}, small[] = {0x3057, 16, 0x3056, 16, 0x3038};
        context = create(display, config, nullptr, as);
        if (context) surface = pbuffer(display, config, small);
        if (context && surface) return true;
        rt_log("video: shader list: no second context (EGL error %04X)", error ? (unsigned)error() : 0u);
        close();
        return false;
    }
    void close() {
        if (surface) drop_surface(display, surface);
        if (context) drop_context(display, context);
        surface = context = nullptr;
    }
};

std::atomic<bool> warm_hold{false};                // the app is in the background: wait
void warm_worker(Egl egl, std::vector<std::string> paths) {
    on_worker = true;
    SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_LOW);
    auto t0 = Clock::now();
    std::vector<std::pair<uint64_t, std::string>> todo;
    size_t lines = 0, bad = 0, linked = 0, failed = 0;
    std::string vs, fs;
    for (const std::string& path : paths)
        for (std::string& line : list_lines(path)) {
            ++lines;
            if (!list_source(line, vs, fs)) { ++bad; continue; }
            const uint64_t hash = source_hash(vs + '\0' + fs);
            {
                std::lock_guard<std::mutex> lk(listed_mx);
                if (!listed.insert(hash).second) continue;
            }
            if (!std::filesystem::exists(cache_path(hash))) todo.emplace_back(hash, std::move(line));
        }
    lists_read = true;
    rt_log("video: shader list: %zu programs, %zu to link, read in %.1f s%s", lines, todo.size(),
           std::chrono::duration<double>(Clock::now() - t0).count(), bad ? (", " + std::to_string(bad) + " lines not understood").c_str() : "");
    t0 = Clock::now();
    if (!todo.empty() && egl.make(egl.display, egl.surface, egl.surface, egl.context)) {
        for (auto& [hash, line] : todo) {
            while (warm_hold) SDL_Delay(200);
            if (std::filesystem::exists(cache_path(hash)) || !list_source(line, vs, fs)) continue;     // a draw was first
            if (GLuint p = link(vs, fs)) { save_program(p, hash); glDeleteProgram(p); ++linked; }
            else ++failed;
            if ((linked & 127) == 127) rt_log("video: shader list: %zu of %zu programs linked, %.0f s", linked, todo.size(), std::chrono::duration<double>(Clock::now() - t0).count());
        }
        rt_log("video: shader list: %zu programs linked by the thread in %.1f s, %zu failed", linked,
               std::chrono::duration<double>(Clock::now() - t0).count(), failed);
    } else if (!todo.empty()) rt_log("video: shader list: the second context cannot be used; the programs link when first drawn");
    egl.make(egl.display, nullptr, nullptr, nullptr);
    egl.close();
    egl.release();
}

void warm_read(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return;
    std::string text;
    char buf[65536];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) text.append(buf, n);
    std::fclose(f);
    size_t lines = 0, bad = 0, queued = 0;
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(at, end - at);
        at = end + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        ++lines;
        Warm w;
        if (!list_source(line, w.vs, w.fs)) { ++bad; continue; }
        std::string source = w.vs + '\0' + w.fs;
        w.hash = source_hash(source);
        if (!listed.insert(w.hash).second) continue;              // in a list already
        if (std::filesystem::exists(cache_path(w.hash))) continue;  // the cache has it
        warm_order.push_back(source);
        warming.emplace(std::move(source), std::move(w));
        ++queued;
    }
    rt_log("video: shader list %s: %zu programs, %zu to link%s", path.c_str(), lines, queued,
           bad ? (", " + std::to_string(bad) + " lines not understood").c_str() : "");
}

void warm_start() {
    if (g_vk) {
        VkglWarm w;
        if (!opt.shader_cache.empty()) w.folder = opt.shader_cache + "/vulkan";
        else if (const char* e = std::getenv("WIIKIT_VKFOLDER")) w.folder = e;
        if (const char* e = std::getenv("WIIKIT_SHADERPACK")) w.packs.push_back(e);
        if (const char* e = std::getenv("WIIKIT_PIPELINES")) w.lists.push_back(e);
        for (const std::string& p : opt.shader_lists) w.lists.push_back(p);
        if (!opt.shader_list.empty()) w.lists.push_back(opt.shader_list);
        { std::string vs, fs; gx_shader_general(vs, fs); vkgl_general(vs, fs); }
        vkgl_warm(w, list_source);
        return;
    }
    if (opt.shader_cache.empty()) return;
    source_hash("");                                          // the driver's name, asked for on this thread
    if (Egl egl; g_es && !gles_left_out("worker") && egl.open()) {
        std::vector<std::string> paths = opt.shader_lists;
        if (!opt.shader_list.empty()) paths.push_back(opt.shader_list);
        lists_read = false;
        std::thread(warm_worker, egl, std::move(paths)).detach();
        return;
    }
    for (const std::string& path : opt.shader_lists) warm_read(path);
    if (!opt.shader_list.empty()) warm_read(opt.shader_list);
    warm_total = (int)warming.size();
    if (!warm_total) return;
    bool parallel = SDL_GL_ExtensionSupported("GL_KHR_parallel_shader_compile") ||
                    SDL_GL_ExtensionSupported("GL_ARB_parallel_shader_compile");
    if (parallel && !(g_es && gles_left_out("parallel"))) {
        using MaxThreads = void(APIENTRY*)(GLuint);
        auto max_threads = reinterpret_cast<MaxThreads>(SDL_GL_GetProcAddress("glMaxShaderCompilerThreadsKHR"));
        if (!max_threads) max_threads = reinterpret_cast<MaxThreads>(SDL_GL_GetProcAddress("glMaxShaderCompilerThreadsARB"));
        if (max_threads) max_threads(0xFFFFFFFF);            // as many as the driver likes
    } else {
        rt_log("video: shader list: the driver cannot link in the background; the programs link when first drawn");
        warming.clear();
        warm_order.clear();
        warm_total = 0;
        return;
    }
    warm_t0 = Clock::now();
}

// once per turn of the renderer's loop: start a few, finish the ready ones
void warm_poll() {
    if (!list_later.empty() && lists_read) {
        for (auto& [hash, line] : list_later) list_write(hash, line);
        list_later.clear();
    }
    if (!warm_total) return;
    constexpr int RUNNING = 16, STARTS = 4;
    for (int k = 0; k < STARTS && warm_running < RUNNING && !warm_order.empty();) {
        std::string source = std::move(warm_order.front());
        warm_order.pop_front();
        auto w = warming.find(source);
        if (w == warming.end()) continue;                       // a draw took it
        w->second.l = link_start(w->second.vs, w->second.fs);
        w->second.started = true;
        ++warm_running;
        ++k;
    }
    for (auto w = warming.begin(); w != warming.end();) {
        if (!w->second.started) { ++w; continue; }
        GLint done = 0;
        glGetProgramiv(w->second.l.p, GL_COMPLETION_STATUS_KHR, &done);
        if (!done) { ++w; continue; }
        GLuint p = link_finish(w->second.l, w->second.vs, w->second.fs);
        if (p) save_program(p, w->second.hash);
        programs_by_source.emplace(w->first, p);                // where the first draw with it looks
        --warm_running;
        ++warm_done;
        w = warming.erase(w);
    }
    if (warming.empty()) {
        rt_log("video: shader list: %d of %d programs linked in the background in %.1f s", warm_done, warm_total,
               std::chrono::duration<double>(Clock::now() - warm_t0).count());
        warm_total = 0;
    }
}

// ---- draws --------------------------------------------------------------------------------------
GLuint program_for(uint8_t vflags) {
    std::string key = gx_shader_key(bp, xf, vflags);
    auto it = programs.find(key);
    if (it != programs.end()) return it->second;
    std::string vs, fs;
    gx_shader_gen(bp, xf, vflags, vs, fs);
    std::string source = vs + '\0' + fs;
    if (auto same = programs_by_source.find(source); same != programs_by_source.end()) {
        programs.emplace(std::move(key), same->second);
        return same->second;
    }
    if (g_vk) {
        GxShaderReg r[GX_SHADER_REGS_MAX];
        std::string line = list_line(r, gx_shader_regs(bp, xf, vflags, r)), v2, f2;
        if (!list_source(line, v2, f2) || v2 != vs || f2 != fs) line.clear();          // (list_add)
        uint32_t packed[GX_SHADER_PACKED];
        gx_shader_pack(bp, vflags, packed);
        const GLuint p = vkgl_program(vs, fs, line, packed);
        ++cnt.programs;
        programs_by_source.emplace(std::move(source), p);
        programs.emplace(std::move(key), p);
        return p;
    }
    uint64_t hash = source_hash(source);
    // WIIKIT_PERF=1: links that hold up the frame (a scene's first sight)
    const bool tell = g_vperf_on;
    auto t0 = Clock::now();
    GLuint p = 0;
    const char* how = "linked";
    if (auto w = warming.find(source); w != warming.end()) {
        // in the shader list, not linked yet: the draw waits for the rest
        if (w->second.started) { p = link_finish(w->second.l, vs, fs); how = "waited for (listed)"; --warm_running; }
        else p = link(vs, fs);
        warming.erase(w);
        if (p) { ++cnt.linked; save_program(p, hash); }
    } else if ((p = load_program(hash))) {
        ++cnt.cached;
    } else if ((p = link(vs, fs))) {
        ++cnt.linked;
        save_program(p, hash);
    }
    double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
    if (tell && ms >= 20) rt_log("video: program %llu %s in %.1f ms", (unsigned long long)cnt.programs, how, ms);
    list_add(vflags, source, hash);
    programs_by_source.emplace(std::move(source), p);
    if (const char* dir = std::getenv("WIIKIT_SHADERDUMP")) {           // debugging: the sources
        std::string path = std::string(dir) + "/prog_" + std::to_string(cnt.programs) + ".glsl";
        if (FILE* f = std::fopen(path.c_str(), "w")) {
            std::fprintf(f, "%s\n// ---- fragment\n%s", vs.c_str(), fs.c_str());
            std::fclose(f);
        }
        dump_ps = true;
    }
    programs.emplace(std::move(key), p);
    ++cnt.programs;
    return p;
}

uint32_t used_maps(const uint32_t* bp) {
    uint32_t gen = bp[0x00], used = 0;
    int ntev = (int)(gen >> 10 & 15) + 1, nind = (int)(gen >> 16 & 7);
    for (int s = 0; s < ntev; ++s) {
        uint32_t t = bp[0x28 + s / 2] >> (12 * (s & 1));
        if (t & 0x40) used |= 1u << (t & 7);
    }
    for (int i = 0; i < nind && i < 4; ++i) used |= 1u << (bp[0x27] >> (6 * i) & 7);
    return used;
}

void ps_fill(PSUniforms& u) {
    std::memset(&u, 0, sizeof u);
    std::memcpy(u.reg, tev_reg, sizeof u.reg);
    std::memcpy(u.konst, tev_konst, sizeof u.konst);
    u.alpha[0] = (int32_t)(bp[0xF3] & 255);
    u.alpha[1] = (int32_t)(bp[0xF3] >> 8 & 255);
    u.alpha[2] = (int32_t)(bp[0x42] & 255);
    for (int m = 0; m < 8; ++m) {
        uint32_t img0 = bp[0x88 + (m & 3) + (m >= 4 ? 0x20 : 0)];
        u.texdim[m][0] = 1.0f / (float)(((img0 & 0x3FF) + 1) * 128);
        u.texdim[m][1] = 1.0f / (float)(((img0 >> 10 & 0x3FF) + 1) * 128);
        u.texdim[m][2] = (float)(((bp[0x30 + 2 * m] & 0xFFFF) + 1) * 128);
        u.texdim[m][3] = (float)(((bp[0x31 + 2 * m] & 0xFFFF) + 1) * 128);
    }
    for (int i = 0; i < 4; ++i) {
        uint32_t r = bp[0x25 + i / 2] >> (8 * (i & 1));
        u.indscale[i][0] = (int32_t)(r & 15);
        u.indscale[i][1] = (int32_t)(r >> 4 & 15);
    }
    if (g_es)                                                  // ES's samplers have no LOD bias: the shader adds it
        for (int m = 0; m < 8; ++m)
            u.indscale[m >> 1][2 + (m & 1)] = (int8_t)(bp[0x80 + (m & 3) + (m >= 4 ? 0x20 : 0)] >> 9 & 0xFF);
    for (int m = 0; m < 3; ++m) {
        uint32_t c0 = bp[0x06 + 3 * m], c1 = bp[0x07 + 3 * m], c2 = bp[0x08 + 3 * m];
        int32_t scale = (int32_t)((c0 >> 22 & 3) | (c1 >> 22 & 3) << 2 | (c2 >> 22 & 3) << 4);
        int32_t r0[4] = {s11(c0), s11(c1), s11(c2), 17 - scale};
        int32_t r1[4] = {s11(c0 >> 11), s11(c1 >> 11), s11(c2 >> 11), 17 - scale};
        std::memcpy(u.indmtx[2 * m], r0, sizeof r0);
        std::memcpy(u.indmtx[2 * m + 1], r1, sizeof r1);
    }
    if (bp[0xF1] >> 21 & 7) {                                  // fog (gxshader.cpp)
        // A and C: a sign, an 8-bit exponent and an 11-bit mantissa, a float's
        // top 20 bits
        uint32_t a = (bp[0xEE] & 0xFFFFF) << 12, c = (bp[0xF1] & 0xFFFFF) << 12;
        std::memcpy(&u.fogf[0], &a, 4);
        std::memcpy(&u.fogf[1], &c, 4);
        // the range's centre is in the viewport's coordinates, the scissor offset in
        // (at scale here: the shader then divides by 1)
        u.fogf[2] = (float)((int)(bp[0xE8] & 0x3FF) - s10(bp[0x59]) * 2) * (float)Q / 4;
        u.fogf[3] = std::fabs(fx(0x101A)) * (float)Q / 4;
        u.fogi[0] = (int32_t)(bp[0xEF] & 0xFFFFFF);
        u.fogi[1] = (int32_t)(bp[0xF0] & 31);
        u.fogi[2] = (int32_t)(bp[0xF2] & 0xFFFFFF);
        u.fogi[3] = 1;
        for (int i = 0; i < 12; ++i) {
            int j = i < 10 ? i : 9;
            u.fogk[i / 4][i % 4] = (float)(bp[0xE9 + j / 2] >> (12 * (j & 1)) & 0xFFF) / 256.0f;
        }
    }
}
void set_ps_uniforms() {
    PSUniforms u;
    ps_fill(u);
    if (dump_ps) {
        dump_ps = false;
        std::string t = "video: program " + std::to_string(cnt.programs - 1) + " uniforms:";
        for (int i = 0; i < 4; ++i) t += " reg" + std::to_string(i) + "(" + std::to_string(u.reg[i][0]) + "," + std::to_string(u.reg[i][1]) + "," + std::to_string(u.reg[i][2]) + "," + std::to_string(u.reg[i][3]) + ")";
        for (int i = 0; i < 4; ++i) t += " k" + std::to_string(i) + "(" + std::to_string(u.konst[i][0]) + "," + std::to_string(u.konst[i][1]) + "," + std::to_string(u.konst[i][2]) + "," + std::to_string(u.konst[i][3]) + ")";
        for (int i = 0; i < 8; ++i) t += " td" + std::to_string(i) + "(" + std::to_string(1 / u.texdim[i][0] / 128) + "," + std::to_string(1 / u.texdim[i][1] / 128) + "," + std::to_string(u.texdim[i][2] / 128) + "," + std::to_string(u.texdim[i][3] / 128) + ")";
        for (int i = 0; i < 4; ++i) t += " is" + std::to_string(i) + "(" + std::to_string(u.indscale[i][0]) + "," + std::to_string(u.indscale[i][1]) + ")";
        for (int i = 0; i < 6; ++i) t += " im" + std::to_string(i) + "(" + std::to_string(u.indmtx[i][0]) + "," + std::to_string(u.indmtx[i][1]) + "," + std::to_string(u.indmtx[i][2]) + "," + std::to_string(u.indmtx[i][3]) + ")";
        rt_log("%s", t.c_str());
    }
    if (ps_valid && !std::memcmp(&u, &ps_last, sizeof u)) return;
    if (uni_ptr) {                                             // es_xf_upload left room for it
        std::memcpy(uni_ptr + uni_off, &u, sizeof u);
        glBindBufferRange(GL_UNIFORM_BUFFER, 1, uni_buf, (GLintptr)uni_off, sizeof u);
        uni_off += uni_room(sizeof u);
    } else glNamedBufferSubData(ps_ubo, 0, sizeof u, &u);
    ps_last = u;
    ps_valid = true;
}

void bind_textures() {
    static const GLint wrap[4] = {GL_CLAMP_TO_EDGE, GL_REPEAT, GL_MIRRORED_REPEAT, GL_REPEAT};
    static const GLint minf[8] = {GL_NEAREST, GL_NEAREST_MIPMAP_NEAREST, GL_NEAREST_MIPMAP_LINEAR, GL_NEAREST,
                                  GL_LINEAR, GL_LINEAR_MIPMAP_NEAREST, GL_LINEAR_MIPMAP_LINEAR, GL_LINEAR};
    uint32_t used = used_maps();
    for (int m = 0; m < 8; ++m) {
        if (!(used >> m & 1)) continue;
        GLuint name = 0;
        if (map_src[m] >> 32) {
            name = efb_copy_name((uint32_t)map_src[m]);
        } else {
            auto it = texs.find((uint32_t)map_src[m]);
            if (it != texs.end()) name = it->second.name;
        }
        glBindTextureUnit(m, name);
        int off = (m & 3) + (m >= 4 ? 0x20 : 0);
        uint32_t m0 = bp[0x80 + off], m1 = bp[0x84 + off];
        if (!sampler_set[m] || sampler_mode[m][0] != m0 || sampler_mode[m][1] != m1) {
            GLuint s = samplers[m];
            glSamplerParameteri(s, GL_TEXTURE_WRAP_S, wrap[m0 & 3]);
            glSamplerParameteri(s, GL_TEXTURE_WRAP_T, wrap[m0 >> 2 & 3]);
            glSamplerParameteri(s, GL_TEXTURE_MAG_FILTER, (m0 >> 4 & 1) ? GL_LINEAR : GL_NEAREST);
            glSamplerParameteri(s, GL_TEXTURE_MIN_FILTER, minf[m0 >> 5 & 7]);
            glSamplerParameterf(s, GL_TEXTURE_LOD_BIAS, (float)(int8_t)(m0 >> 9 & 0xFF) / 32.0f);
            glSamplerParameterf(s, GL_TEXTURE_MIN_LOD, (float)(m1 & 0xFF) / 16.0f);
            glSamplerParameterf(s, GL_TEXTURE_MAX_LOD, (float)(m1 >> 8 & 0xFF) / 16.0f);
            sampler_mode[m][0] = m0;
            sampler_mode[m][1] = m1;
            sampler_set[m] = true;
        }
        glBindSampler(m, samplers[m]);
    }
}

// A VC_DRAW's pieces, drawn with one call. pieces: their counts; vtx: their vertices, one after another.
void draw(uint8_t prim, uint8_t vflags, const uint8_t* pieces, uint32_t npieces, const uint8_t* vtx) {
    uint32_t n = 0;
    size_t vsz = vtx_bytes(vflags);
    for (uint32_t i = 0, k; i < npieces; ++i) {
        std::memcpy(&k, pieces + 4 * (size_t)i, 4);
        n += k;
    }
    uint32_t cull = bp[0x00] >> 14 & 3;
    bool tri = prim < 0xA8;
    const ib::Draw* twice = again ? &ib_now.f.draws[ib_index] : nullptr;     // drawn before: its program and vertices are known
    if (!twice) draw_base = -1;
    else if (twice->base < 0) return;
    if (tri && cull == 3) return;
    uint32_t cm = bp[0x41];
    bool has_alpha = (bp[0x43] & 7) == 1;
    // the source's alpha is asked for twice: as the blend factor, and replaced by a fixed one as what is written
    const bool two_alphas = cm & 1 && !(cm >> 11 & 1) && (bp[0x42] >> 8 & 1) &&
                            ((cm >> 8 & 7) == 4 || (cm >> 8 & 7) == 5 || (cm >> 5 & 7) == 4 || (cm >> 5 & 7) == 5);
    const bool both_seen = two_alphas && has_alpha && (cm >> 4 & 1);
    if (!twice) { cnt.two_alphas += both_seen; cnt.logic += !(cm & 1) && (cm >> 1 & 1) && (cm >> 12 & 15) != 3 && (cm >> 12 & 15) != 5; }
    // without a second blend colour: blended right, and the alpha written is the blend's (wrong only if both are seen)
    const uint32_t bp42 = bp[0x42];
    if (g_es && !g_gles.dual_source && two_alphas) bp[0x42] &= ~0x100u;
    GLuint prog = twice ? twice->prog : program_for(vflags & (uint8_t)~VTX_SMALL);
    bp[0x42] = bp42;
    if (!prog) return;
    draw_prog = prog;
    if (!twice) ++cnt.draws;
    glBindFramebuffer(GL_FRAMEBUFFER, efb_fbo);
    glUseProgram(prog);

    int offx = s10(bp[0x59]) * 2, offy = s10(bp[0x59] >> 10) * 2;
    float wd = std::fabs(fx(0x101A)), ht = std::fabs(fx(0x101B));
    const float s = (float)Q / 4;
    float vx = (fx(0x101D) - wd - (float)offx) * s, vy = (fx(0x101E) - ht - (float)offy) * s;
    float vw = 2 * wd * s, vh = 2 * ht * s;
    if (g_es) {                                                // whole pixels around it, the rest in the shader
        float ix = std::floor(vx), iy = std::floor(vy);
        float iw = std::max(1.0f, std::ceil(vx + vw) - ix), ih = std::max(1.0f, std::ceil(vy + vh) - iy);
        glViewport((GLint)ix, (GLint)iy, (GLsizei)iw, (GLsizei)ih);
        const float view[4] = {vw / iw, vh / ih, (2 * (vx - ix) + vw) / iw - 1, (2 * (vy - iy) + vh) / ih - 1};
        if (std::memcmp(view, es_view, sizeof view)) { std::memcpy(es_view, view, sizeof view); es_xf_dirty = true; }
    } else glViewportIndexedf(0, vx, vy, vw, vh);
    int sx0 = (int)(bp[0x20] >> 12 & 0x7FF) - offx, sy0 = (int)(bp[0x20] & 0x7FF) - offy;
    int sx1 = (int)(bp[0x21] >> 12 & 0x7FF) - offx + 1, sy1 = (int)(bp[0x21] & 0x7FF) - offy + 1;
    sx0 = std::max(sx0, 0); sy0 = std::max(sy0, 0); sx1 = std::min(sx1, EFB_W); sy1 = std::min(sy1, EFB_H);
    if (sx1 <= sx0 || sy1 <= sy0) return;
    glEnable(GL_SCISSOR_TEST);
    glScissor(px(sx0), px(sy0), px(sx1) - px(sx0), px(sy1) - px(sy0));

    static const GLenum zf[8] = {GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS};
    uint32_t zm = bp[0x40];
    if (zm & 1) { glEnable(GL_DEPTH_TEST); glDepthFunc(zf[zm >> 1 & 7]); }
    else glDisable(GL_DEPTH_TEST);
    glDepthMask(zm >> 4 & 1);
    glDepthRangef(0, gx_depth_far(zm));

    glColorMask(cm >> 3 & 1, cm >> 3 & 1, cm >> 3 & 1, (cm >> 4 & 1) && has_alpha);
    if (cm & 1) {
        glDisable(GL_COLOR_LOGIC_OP);
        glEnable(GL_BLEND);
        if (cm >> 11 & 1) {                                      // subtract: dst - src
            glBlendEquation(GL_FUNC_REVERSE_SUBTRACT);
            glBlendFuncSeparate(GL_ONE, GL_ONE, GL_ONE, GL_ONE);
        } else {
            GLenum da = has_alpha ? GL_DST_ALPHA : GL_ONE, ida = has_alpha ? GL_ONE_MINUS_DST_ALPHA : GL_ZERO;
            const bool one = g_es && !g_gles.dual_source;
            const GLenum sa = one ? GL_SRC_ALPHA : GL_SRC1_ALPHA, isa = one ? GL_ONE_MINUS_SRC_ALPHA : GL_ONE_MINUS_SRC1_ALPHA;
            const GLenum src[8] = {GL_ZERO, GL_ONE, GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR, sa, isa, da, ida};
            const GLenum dst[8] = {GL_ZERO, GL_ONE, GLenum(one ? GL_SRC_COLOR : GL_SRC1_COLOR),
                                   GLenum(one ? GL_ONE_MINUS_SRC_COLOR : GL_ONE_MINUS_SRC1_COLOR), sa, isa, da, ida};
            GLenum sf = src[cm >> 8 & 7], df = dst[cm >> 5 & 7];
            glBlendEquation(GL_FUNC_ADD);
            glBlendFuncSeparate(sf, df, sf, df);
        }
    } else if (cm >> 1 & 1) {
        static const GLenum lo[16] = {GL_CLEAR, GL_AND, GL_AND_REVERSE, GL_COPY, GL_AND_INVERTED, GL_NOOP,
                                      GL_XOR, GL_OR, GL_NOR, GL_EQUIV, GL_INVERT, GL_OR_REVERSE,
                                      GL_COPY_INVERTED, GL_OR_INVERTED, GL_NAND, GL_SET};
        if (g_es) {
            // ES has no logic operations: a blend that is right where each bit
            // is all on or all off, and near it between. 0xFFFF: none is near
            static const GLenum bl[16][2] = {{GL_ZERO, GL_ZERO}, {GL_DST_COLOR, GL_ZERO}, {GL_ONE_MINUS_DST_COLOR, GL_ZERO}, {GL_ONE, GL_ZERO},
                {GL_ZERO, GL_ONE_MINUS_SRC_COLOR}, {GL_ZERO, GL_ONE}, {GL_ONE_MINUS_DST_COLOR, GL_ONE_MINUS_SRC_COLOR}, {GL_ONE_MINUS_DST_COLOR, GL_ONE},
                {0xFFFF}, {0xFFFF}, {0xFFFF}, {0xFFFF}, {0xFFFF}, {0xFFFF}, {0xFFFF}, {0xFFFF}};
            const uint32_t op = cm >> 12 & 15;
            static uint32_t told = 1u << 0 | 1u << 3 | 1u << 5;    // these three are exact
            if (!(told >> op & 1)) { told |= 1u << op; rt_log("video: logic operation %u, not in OpenGL ES: %s", op, bl[op][0] == 0xFFFF ? "drawn without it" : "blended in its place"); }
            if (op == 3 || bl[op][0] == 0xFFFF) glDisable(GL_BLEND);
            else { glEnable(GL_BLEND); glBlendEquation(GL_FUNC_ADD); glBlendFuncSeparate(bl[op][0], bl[op][1], bl[op][0], bl[op][1]); }
        } else {
        glDisable(GL_BLEND);
        glEnable(GL_COLOR_LOGIC_OP);
        glLogicOp(lo[cm >> 12 & 15]);
        }
    } else {
        glDisable(GL_BLEND);
        glDisable(GL_COLOR_LOGIC_OP);
    }
    // GX's front faces are clockwise on screen: counter-clockwise for GL,
    // whose y runs the other way over the same rows
    if (tri && cull) { glEnable(GL_CULL_FACE); glCullFace(cull == 1 ? GL_BACK : GL_FRONT); }
    else glDisable(GL_CULL_FACE);

    if (twice) ib::apply(xf, *twice, ib_now.f, ib_old.f, ib_res, ib_undo, xf_touch);
    xf_upload();
    if (twice) ib::undo(xf, ib_undo, xf_touch);
    set_ps_uniforms();
    bind_textures();

    if (efb_dumping() && std::getenv("WIIKIT_DRAWLOG")) {         // debugging: where each draw lands
        static FILE* lf = std::fopen("drawlog.txt", "w");
        GVtx v0;
        if (vflags & VTX_SMALL) vtx_widen(vtx, v0);
        else std::memcpy(&v0, vtx, sizeof v0);
        uint32_t pm = v0.mtx[0] * 4u;
        float pos[3];
        for (int r = 0; r < 3; ++r)
            pos[r] = fx(pm + r * 4) * v0.pos[0] + fx(pm + r * 4 + 1) * v0.pos[1] + fx(pm + r * 4 + 2) * v0.pos[2] + fx(pm + r * 4 + 3);
        float c[4];
        if (xf[0x1026] == 0) { c[0] = fx(0x1020) * pos[0] + fx(0x1021) * pos[2]; c[1] = fx(0x1022) * pos[1] + fx(0x1023) * pos[2];
                               c[2] = fx(0x1024) * pos[2] + fx(0x1025); c[3] = -pos[2]; }
        else { c[0] = fx(0x1020) * pos[0] + fx(0x1021); c[1] = fx(0x1022) * pos[1] + fx(0x1023);
               c[2] = fx(0x1024) * pos[2] + fx(0x1025); c[3] = 1; }
        std::fprintf(lf, "%ld prim %02X n %u zm %X cm %X pix %X at %X ztex %X fog %X | vp %g %g %g %g %g %g | proj%u %g %g %g %g %g %g | "
                     "mtx %u obj %g %g %g eye %g %g %g ndc %g %g w %g | tev %u chans %u\n",
                     (long)cnt.draws, prim, n, bp[0x40], bp[0x41], bp[0x43], bp[0xF3], bp[0xF4], bp[0xF1],
                     fx(0x101A), fx(0x101B), fx(0x101C), fx(0x101D), fx(0x101E), fx(0x101F),
                     xf[0x1026], fx(0x1020), fx(0x1021), fx(0x1022), fx(0x1023), fx(0x1024), fx(0x1025),
                     v0.mtx[0], v0.pos[0], v0.pos[1], v0.pos[2], pos[0], pos[1], pos[2], c[0] / c[3], c[1] / c[3], c[3],
                     (bp[0x00] >> 10 & 15) + 1, xf[0x1009] & 3);
    }
    const bool shown = efb_dumping() && !twice && show_draw(cnt.draws);      // debugging: all about one draw
    if (shown) {
        efb_dump(("draw" + std::to_string(cnt.draws) + "a").c_str());
        std::string s = "draw " + std::to_string(cnt.draws) + ": stages";
        char b[256];
        auto add = [&](const char* f, auto... a) { std::snprintf(b, sizeof b, f, a...); s += b; };
        for (uint32_t i = 0; i <= (bp[0] >> 10 & 15); ++i)
            add(" [%u: order %03X col %06X alpha %06X konst %06X]", i, bp[0x28 + i / 2] >> (i & 1 ? 12 : 0) & 0x3FF, bp[0xC0 + 2 * i] & 0xFFFFFF, bp[0xC1 + 2 * i] & 0xFFFFFF, bp[0xF6 + i / 2] & 0xFFFFFF);
        add(" chan0 %X/%X mat %08X amb %08X", xf[0x100E], xf[0x1010], xf[0x100C], xf[0x100A]);
        for (int m = 0; m < 8; ++m) if (used_maps() >> m & 1) {
            auto it = texs.find((uint32_t)map_src[m]);
            add(" map%d %s %08X %dx%d", m, map_src[m] >> 32 ? "copy" : "texture", (uint32_t)map_src[m], it != texs.end() ? it->second.w : 0, it != texs.end() ? it->second.h : 0);
            if (it != texs.end() && !(map_src[m] >> 32)) {     // its picture: RGB, and the alpha beside it
                const Tex& t = it->second;
                std::vector<uint8_t> px((size_t)t.w * t.h * 4), two((size_t)t.w * t.h * 8);
                glGetTextureImage(t.name, 0, GL_RGBA, GL_UNSIGNED_BYTE, (GLsizei)px.size(), px.data());
                for (int y = 0; y < t.h; ++y) for (int x = 0; x < t.w; ++x) {
                    const uint8_t* s4 = &px[((size_t)y * t.w + x) * 4];
                    uint8_t* l = &two[((size_t)y * t.w * 2 + x) * 4];
                    uint8_t* r = l + (size_t)t.w * 4;
                    l[0] = s4[0], l[1] = s4[1], l[2] = s4[2], r[0] = r[1] = r[2] = s4[3], l[3] = r[3] = 255;
                }
                char name[64];
                std::snprintf(name, sizeof name, "draw%llu_map%d.png", (unsigned long long)cnt.draws, m);
                write_png(name, t.w * 2, t.h, two.data());
            }
        }
        add(" swap %X %X %X %X %X %X %X %X", bp[0xF6] & 15, bp[0xF7] & 15, bp[0xF8] & 15, bp[0xF9] & 15, bp[0xFA] & 15, bp[0xFB] & 15, bp[0xFC] & 15, bp[0xFD] & 15);
        const uint8_t* q = vtx;
        for (uint32_t i = 0; i < npieces; ++i) {
            uint32_t k;
            std::memcpy(&k, pieces + 4 * (size_t)i, 4);
            for (uint32_t j = 0; j < k; ++j, q += vtx_bytes(vflags)) {
                GVtx w;
                if (vflags & VTX_SMALL) vtx_widen(q, w); else std::memcpy(&w, q, sizeof w);
                add("\n  %g %g %g  tc %g %g  col %02X%02X%02X%02X %02X%02X%02X%02X", w.pos[0], w.pos[1], w.pos[2], w.tc[0][0], w.tc[0][1],
                    w.col[0][0], w.col[0][1], w.col[0][2], w.col[0][3], w.col[1][0], w.col[1][1], w.col[1][2], w.col[1][3]);
            }
        }
        rt_log("%s", s.c_str());
    }
    bool bent = false;                                         // vertices of its own the second time
    if (twice && twice->match >= 0 && twice->mesh != ib_old.f.draws[(size_t)twice->match].mesh)
        bent = ib::bend(*twice, ib_old.f.draws[(size_t)twice->match], prim, ib_bent);
    ibs.bent += bent;
    use_vao(!bent && vflags & VTX_SMALL ? vao_small : vao);
    if (bent) vsz = sizeof(GVtx);
    size_t bytes = twice && !bent ? 0 : (size_t)n * vsz;
    if (bytes) {
        // a draw never straddles two quarters; offsets are whole vertices of its kind
        vbo_off = (vbo_off + vsz - 1) / vsz * vsz;
        if (vbo_off + bytes > (vbo_q + 1) * VBO_QUARTER) {            // on to the next quarter: fence this one
            vbo_fence[vbo_q] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
            vbo_q = (vbo_q + 1) % 4;
            vbo_off = (vbo_q * VBO_QUARTER + vsz - 1) / vsz * vsz;
            if (vbo_fence[vbo_q]) {
                glClientWaitSync(vbo_fence[vbo_q], GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ull);
                glDeleteSync(vbo_fence[vbo_q]);
                vbo_fence[vbo_q] = nullptr;
            }
        }
    }
    GLint base = twice && !bent ? twice->base : (GLint)(vbo_off / vsz);
    if (bytes) std::memcpy(vbo_ptr + vbo_off, bent ? (const uint8_t*)ib_bent.data() : vtx, bytes);
    if (!twice) { draw_base = base; ib_now.bytes += bytes; }
    static std::vector<GLint> firsts;
    static std::vector<GLsizei> counts;
    static std::vector<const void*> offsets;
    firsts.clear();
    counts.clear();
    for (uint32_t i = 0, at = 0, k; i < npieces; ++i) {       // the pieces' vertices, one after another
        std::memcpy(&k, pieces + 4 * (size_t)i, 4);
        firsts.push_back(base + (GLint)at);
        counts.push_back((GLsizei)k);
        at += k;
    }
    if (bytes && !vbo_mapped) glNamedBufferSubData(vbo, (GLintptr)vbo_off, (GLsizeiptr)bytes, vbo_ptr + vbo_off);
    vbo_off += bytes;
    GLenum mode;
    switch (prim) {
    case 0x80: case 0x88:                                      // quads: a static index buffer of their triangles
        for (GLsizei& k : counts) k = k / 4 * 6;
        offsets.assign(npieces, nullptr);
        if (npieces == 1) glDrawElementsBaseVertex(GL_TRIANGLES, counts[0], GL_UNSIGNED_INT, nullptr, base);
        else glMultiDrawElementsBaseVertex(GL_TRIANGLES, counts.data(), GL_UNSIGNED_INT, offsets.data(),
                                           (GLsizei)npieces, firsts.data());
        mode = 0;
        break;
    case 0x90: mode = GL_TRIANGLES; break;
    case 0x98: mode = GL_TRIANGLE_STRIP; break;
    case 0xA0: mode = GL_TRIANGLE_FAN; break;
    case 0xA8: mode = GL_LINES; break;
    case 0xB0: mode = GL_LINE_STRIP; break;
    default: mode = GL_POINTS; break;
    }
    if (mode == GL_TRIANGLE_STRIP || mode == GL_TRIANGLE_FAN)   // the game sends empty ones; some drivers call that an error
        for (GLsizei& k : counts) if (k < 3) k = 0;
    if (mode && npieces == 1) { if (counts[0]) glDrawArrays(mode, base, counts[0]); }
    else if (mode) glMultiDrawArrays(mode, firsts.data(), counts.data(), (GLsizei)npieces);
    if (shown) efb_dump(("draw" + std::to_string(cnt.draws) + "b").c_str());
    if (efb_dump_every && efb_dumping()) {
        static long k = 0;
        if (++k % efb_dump_every == 0) {
            char tag[32];
            std::snprintf(tag, sizeof tag, "draw%05ld", k);
            efb_dump(tag);
        }
    }
}

// ---- the same with Vulkan (vkgl.cpp) ----------------------------------------------------------------
// The rest of the record, from the command being drawn: what is drawn until
// the next EFB copy. A phone's chip loads and stores the pass's area for every
// pass, and a frame has twenty, most of them small.
VkglPass look_ahead() {
    auto rd = [](const uint8_t*& p, auto v) { std::memcpy(&v, p, sizeof v); p += sizeof v; return v; };
    VkglPass c;
    c.x0 = c.y0 = 1 << 20;
    uint32_t b20 = bp[0x20], b21 = bp[0x21], b59 = bp[0x59], b40 = bp[0x40];
    float v[6];                                        // the viewport, XF 0x101A on
    std::memcpy(v, &xf[0x101A], sizeof v);
    uint32_t mark = bp[VIDEO_BELOW_MARK];
    const float sc = (float)Q / 4;
    for (const uint8_t* p = ahead; p < ahead_end;) {
        switch (*p++) {
        case VC_BP: {
            const uint32_t w = rd(p, uint32_t{}), val = w & 0xFFFFFF;
            switch (w >> 24) {
            case 0x20: b20 = val; break;
            case 0x21: b21 = val; break;
            case 0x59: b59 = val; break;
            case 0x40: b40 = val; break;
            case VIDEO_BELOW_MARK: mark = val; break;
            case 0x52: c.known = true; return c;
            default: break;
            }
            break;
        }
        case VC_XF: {
            const uint32_t a = rd(p, uint16_t{}), n = rd(p, uint16_t{});
            for (uint32_t i = std::max(a, 0x101Au); i < std::min(a + n, 0x1020u); ++i) std::memcpy(&v[i - 0x101A], p + (i - a) * 4, 4);
            p += 4u * n;
            break;
        }
        case VC_DRAW: {
            uint32_t pieces;
            std::memcpy(&pieces, p + 2, 4);
            p += VTX_HEAD - 1 + 4 * (size_t)pieces;
            if (below_on && below_mark(mark) != below_at) { if (again) break; return c; }        // it goes elsewhere, and something comes back
            const int ox = s10(b59) * 2, oy = s10(b59 >> 10) * 2;
            int x0 = px(std::max((int)(b20 >> 12 & 0x7FF) - ox, 0)), y0 = px(std::max((int)(b20 & 0x7FF) - oy, 0));
            int x1 = px(std::min((int)(b21 >> 12 & 0x7FF) - ox + 1, EFB_W)), y1 = px(std::min((int)(b21 & 0x7FF) - oy + 1, EFB_H));
            const float hw = std::fabs(v[0]), hh = std::fabs(v[1]), mx = v[3] - (float)ox, my = v[4] - (float)oy;
            auto in = [](float f) { return (int)std::clamp(f, -4096.0f, 8192.0f); };
            x0 = std::max(x0, in((mx - hw) * sc) - 2); y0 = std::max(y0, in((my - hh) * sc) - 2);
            x1 = std::min(x1, in((mx + hw) * sc) + 2); y1 = std::min(y1, in((my + hh) * sc) + 2);
            if (x1 <= x0 || y1 <= y0) break;
            if (video_wide() > 0) { x0 = std::max(in((mx - hw) * sc) - 2, 0); x1 = std::min(in((mx + hw) * sc) + 2, px(EFB_W)); }       // what it is cut to moves with it
            c.x0 = std::min(c.x0, x0); c.y0 = std::min(c.y0, y0); c.x1 = std::max(c.x1, x1); c.y1 = std::max(c.y1, y1);
            if (b40 & 1) { c.test = true; c.write |= b40 >> 4 & 1; c.deep |= (b40 >> 4 & 1) || (b40 >> 1 & 7) != 7; }
            break;
        }
        case VC_TEXUP: {
            p += TEX_HEAD - 1 + 8;
            break;
        }
        case VC_TEXBIND: case VC_TEXEFB: p += 5; break;
        case VC_TEXDROP: p += 4; break;
        case VC_FRAME: c.known = true; return c;
        default: break;
        }
    }
    return c;                                          // the piece of the record ends first: anything may come
}

// Whether a copy to this address, made now, is made again before any draw has read it: the game makes some for effects
// that are off (the city: two of the depth a frame). Only what this piece of the record shows counts.
bool copy_unread(uint32_t dest) {
    auto rd = [](const uint8_t*& p, auto v) { std::memcpy(&v, p, sizeof v); p += sizeof v; return v; };
    uint32_t r[0x100];
    std::memcpy(r, bp, sizeof r);
    uint32_t bound = 0;
    for (int m = 0; m < 8; ++m) bound |= (uint32_t)(map_src[m] == (1ull << 32 | dest)) << m;
    for (const uint8_t* p = ahead; p < ahead_end;) {
        switch (*p++) {
        case VC_BP: {
            const uint32_t w = rd(p, uint32_t{});
            r[w >> 24] = w & 0xFFFFFF;
            if (w >> 24 == 0x52 && !(w >> 14 & 1) && (r[0x4B] & 0xFFFFFF) << 5 == dest) return true;
            break;
        }
        case VC_XF: { p += 2; const uint32_t n = rd(p, uint16_t{}); p += 4u * n; break; }
        case VC_DRAW: {
            uint32_t pieces;
            std::memcpy(&pieces, p + 2, 4);
            p += VTX_HEAD - 1 + 4 * (size_t)pieces;
            if (bound && bound & used_maps(r)) return false;
            break;
        }
        case VC_TEXUP: {
            bound &= ~(1u << rd(p, uint8_t{}));
            p += TEX_HEAD - 2 + 8;
            break;
        }
        case VC_TEXBIND: { bound &= ~(1u << rd(p, uint8_t{})); p += 4; break; }
        case VC_TEXEFB: { const uint32_t m = rd(p, uint8_t{}); bound = (bound & ~(1u << m)) | (uint32_t)(rd(p, uint32_t{}) == dest) << m; break; }
        case VC_TEXDROP: p += 4; break;
        case VC_DRAWDONE: break;
        default: return false;                         // the frame's end
        }
    }
    return false;
}
// The pixels this draw paints over whatever they were: a rectangle that lies straight, no blending, nothing discarded.
void paints_over(uint8_t prim, uint32_t n, const float* first, size_t vsz, const VkglDraw& d, bool has_alpha, int over[4]) {
    const uint32_t cm = bp[0x41], zm = bp[0x40], at = bp[0xF3], c0 = at >> 16 & 7, c1 = at >> 19 & 7, logic = at >> 22 & 3;
    if (n != 4 || (prim != 0x80 && prim != 0x98) || cm & 1 || (cm >> 1 & 1 && (cm >> 12 & 15) != 3) || !(cm >> 3 & 1)) return;
    if ((has_alpha && !(cm >> 4 & 1)) || (zm & 1 && (zm >> 1 & 7) != 7) || xf[0x1026] == 0) return;
    if (!(c0 == 7 && c1 == 7 && logic != 2) && !(logic == 1 && (c0 == 7 || c1 == 7))) return;
    float x[4], y[4];
    for (int i = 0; i < 4; ++i) {
        const uint8_t* v = (const uint8_t*)first + i * vsz;
        float q[3];
        std::memcpy(q, v, sizeof q);
        const uint32_t m = (vsz == sizeof(SVtx) ? v[offsetof(SVtx, mtx)] : v[offsetof(GVtx, mtx)]) * 4u;
        float e[3];
        for (uint32_t r = 0; r < 3; ++r) e[r] = fx(m + r * 4) * q[0] + fx(m + r * 4 + 1) * q[1] + fx(m + r * 4 + 2) * q[2] + fx(m + r * 4 + 3);
        float cx = fx(0x1020) * e[0] + fx(0x1021), cy = fx(0x1022) * e[1] + fx(0x1023);
        const float z = (fx(0x101F) + (fx(0x1024) * e[2] + fx(0x1025)) * fx(0x101C)) / 16777216.0f;
        if (!(z >= 0 && z <= 1)) return;                 // cut away (the effects lie on the near plane itself)
        if (fx(0x101A) < 0) cx = -cx;
        if (fx(0x101B) < 0) cy = -cy;
        const int k = prim == 0x98 && i >= 2 ? 5 - i : i;      // around the rectangle
        x[k] = d.view[0] + (cx * 0.5f + 0.5f) * d.view[2];
        y[k] = d.view[1] + (cy * 0.5f + 0.5f) * d.view[3];
    }
    auto as = [](float a, float b) { return std::fabs(a - b) < 0.01f; };
    if (!(as(x[0], x[1]) && as(x[2], x[3]) && as(y[1], y[2]) && as(y[3], y[0])) && !(as(y[0], y[1]) && as(y[2], y[3]) && as(x[1], x[2]) && as(x[3], x[0]))) return;
    if (const uint32_t cull = bp[0x00] >> 14 & 3) {      // the side it shows, as Vulkan reckons it
        float a = 0;
        for (int i = 0; i < 4; ++i) a -= x[i] * y[(i + 1) & 3] - x[(i + 1) & 3] * y[i];
        if (!(cull == 1 ? a < 0 : a > 0)) return;      // (clockwise is the front)
    }
    const float x0 = std::max(std::min(x[0], x[2]), -9999.0f), x1 = std::min(std::max(x[0], x[2]), 9999.0f), y0 = std::max(std::min(y[0], y[2]), -9999.0f), y1 = std::min(std::max(y[0], y[2]), 9999.0f);
    over[0] = std::max((int)std::ceil(x0 - 0.25f), d.cut[0]); over[1] = std::max((int)std::ceil(y0 - 0.25f), d.cut[1]);
    over[2] = std::min((int)std::floor(x1 + 0.25f), d.cut[0] + d.cut[2]); over[3] = std::min((int)std::floor(y1 + 0.25f), d.cut[1] + d.cut[3]);
}

// how far a marked draw reaches, in the console's pixels
void below_reach(uint8_t vflags, uint32_t n, const uint8_t* v, const float view[4], int x0, int y0, int x1, int y1, float a[4]) {
    const float s = (float)Q / 4;
    float lo[2] = {view[0] / s, view[1] / s}, hi[2] = {(view[0] + view[2]) / s, (view[1] + view[3]) / s};
    const bool flat = xf[0x1026] != 0;
    const uint32_t every = n / 512 + 1;                // of a large model some of its corners
    {
        const size_t vsz = vflags & VTX_SMALL ? sizeof(SVtx) : sizeof(GVtx);
        lo[0] = lo[1] = 1e9f; hi[0] = hi[1] = -1e9f;
        for (uint32_t i = 0; i < n; i += every, v += every * vsz) {
            float q[3];
            std::memcpy(q, v, sizeof q);
            const uint32_t m = (vflags & VTX_SMALL ? v[offsetof(SVtx, mtx)] : v[offsetof(GVtx, mtx)]) * 4u;
            float e[3];
            for (uint32_t r = 0; r < 3; ++r) e[r] = fx(m + r * 4) * q[0] + fx(m + r * 4 + 1) * q[1] + fx(m + r * 4 + 2) * q[2] + fx(m + r * 4 + 3);
            if (!flat && e[2] >= 0) continue;          // behind the camera
            for (uint32_t r = 0; r < 2; ++r) {
                const float c = flat ? e[r] * fx(0x1020 + 2 * r) + fx(0x1021 + 2 * r) : (e[r] * fx(0x1020 + 2 * r) + e[2] * fx(0x1021 + 2 * r)) / -e[2], p = (view[r] + view[2 + r] * ((r ? -c : c) + 1) / 2) / s;
                lo[r] = std::min(lo[r], p); hi[r] = std::max(hi[r], p);
            }
        }
    }
    a[0] = std::max(lo[0], (float)x0); a[1] = std::max(lo[1], (float)y0); a[2] = std::min(hi[0], (float)x1); a[3] = std::min(hi[1], (float)y1);
}
void below_note(const float a[4]) {
    Below& p = below_part[below_at - 1];
    p.large |= bp[VIDEO_BELOW_MARK] & 4;
    float* b = p.box;
    if (!(a[2] > a[0]) || !(a[3] > a[1])) return;
    b[0] = std::min(b[0], a[0]); b[1] = std::min(b[1], a[1]); b[2] = std::max(b[2], a[2]); b[3] = std::max(b[3], a[3]);
}
// The picture for the second screen, from this frame's parts; w x h: the frame's own size on the console.
void below_put(int w, int h) {
    if (below_w <= 0 || below_h <= 0) return;
    Tex& t = below_tex[below_n + 1 & 1];             // the other one may be shown just now
    ensure_tex(t, below_w, below_h, 1);
    static GLuint dark_fbo = 0, dark = 0;            // the ground (a clear would want a depth buffer, too)
    if (!dark_fbo) {
        const uint8_t v = (uint8_t)std::lround(BELOW_DARK * 255);
        std::vector<uint8_t> px(16 * 16 * 4, v);
        for (size_t i = 3; i < px.size(); i += 4) px[i] = 255;
        glCreateTextures(GL_TEXTURE_2D, 1, &dark);
        glTextureStorage2D(dark, 1, GL_RGBA8, 16, 16);
        glTextureSubImage2D(dark, 0, 0, 0, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
        glCreateFramebuffers(1, &dark_fbo);
        glNamedFramebufferTexture(dark_fbo, GL_COLOR_ATTACHMENT0, dark, 0);
    }
    glNamedFramebufferTexture(copy_fbo, GL_COLOR_ATTACHMENT0, t.name, 0);
    glBlitNamedFramebuffer(dark_fbo, copy_fbo, 0, 0, 16, 16, 0, 0, below_w, below_h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    const float wide = (opt.widescreen ? 16.0f / 9 : 4.0f / 3) * (float)h / (float)w;       // a console pixel's shape
    const float W = (float)below_w, H = (float)below_h, edge = H * 0.03f;
    // an OLED: all of it a few points elsewhere every three minutes, within the edge
    static const int every = std::getenv("WIIKIT_BELOWSHIFT") ? std::max(std::atoi(std::getenv("WIIKIT_BELOWSHIFT")), 1) : 180;       // seconds; a test's
    static const signed char way[8][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}, {-1, 1}, {-1, 0}, {-1, -1}, {0, -1}};
    static const auto began = std::chrono::steady_clock::now();
    const signed char* now = way[std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - began).count() / every % 8];
    const float off[2] = {std::round(H * 0.008f) * now[0], std::round(H * 0.008f) * now[1]};
    const bool on[2] = {below_part[0].frame == frame_no, below_part[1].frame == frame_no};
    auto put = [&](int k, const float s[4], const float to[4], bool middle) {          // the area s, whole and in its own shape, into `to`
        const float f = std::min((to[2] - to[0]) / ((s[2] - s[0]) * wide), (to[3] - to[1]) / (s[3] - s[1]));
        const float dw = (s[2] - s[0]) * wide * f, dh = (s[3] - s[1]) * f, x = off[0] + to[0] + (middle ? (to[2] - to[0] - dw) / 2 : 0), y = off[1] + to[1] + (middle ? (to[3] - to[1] - dh) / 2 : 0);
        auto r = [](float v) { return (int)std::lround(v); };
        const float q = (float)Q / 4;
        glBlitNamedFramebuffer(below_part[k].fbo, copy_fbo, r(s[0] * q), r(s[1] * q), r(s[2] * q), r(s[3] * q), r(x), r(y), r(x + dw), r(y + dh), GL_COLOR_BUFFER_BIT, GL_LINEAR);
    };
    if (on[0]) {
        const float* b = below_part[0].box, s[4] = {22, 30, 214, std::max(b[3] + 4, 246.0f)}, to[4] = {edge, edge, on[1] ? W * 0.52f : W - edge, H - edge};      // alone: as large as it goes, in the middle
        put(0, s, to, !on[1]);
    }
    if (on[1]) {
        const float *b = below_part[1].box, to[4] = {on[0] ? W * 0.54f : edge, edge, W - edge, H - edge};
        if (b[2] > b[0] && b[3] > b[1]) put(1, b, to, true);
    }
    ++below_n;
    static const bool tell = std::getenv("WIIKIT_BELOWLOG") != nullptr;
    if (tell && below_n == 1) rt_log("below: a frame is %d x %d", w, h);
    if (tell && below_n % 30 == 0) for (int k = 0; k < 2; ++k) if (on[k]) { const float* b = below_part[k].box; rt_log("below: part %d%s reaches %.0f,%.0f..%.0f,%.0f", k + 1, below_part[k].large ? " large" : "", b[0], b[1], b[2], b[3]); }
}
void below_window() {                                 // on the window's thread, each time round
#ifndef __ANDROID__
    const bool want = g_vk && below_want.load(std::memory_order_relaxed);
    if (want && !below_win) {
        int w = 960, h = 720;
        if (const char* e = std::getenv("WIIKIT_BELOW")) std::sscanf(e, "%dx%d", &w, &h);
        below_win = SDL_CreateWindow("The Last Story, bottom screen", w, h, SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_NOT_FOCUSABLE);
        if (!below_win) { rt_log("video: no second window: %s", SDL_GetError()); below_want = false; }
    } else if (!want && below_win) {
        vkgl_present_below(nullptr, 0, 0, 0);
        SDL_DestroyWindow(below_win);
        below_win = nullptr;
    }
    below_w = below_h = 0;
    if (below_win) SDL_GetWindowSizeInPixels(below_win, &below_w, &below_h);
#else
    std::lock_guard<std::mutex> lk(below_mx);
    if (below_given.news) {
        below_given.news = false;
        if (below_win && below_win != below_given.w) vkgl_present_below(nullptr, 0, 0, 0);
        if (below_win) ANativeWindow_release(below_win);
        below_win = std::exchange(below_given.w, nullptr);
        below_w = below_win ? below_given.width : 0; below_h = below_win ? below_given.height : 0;
        rt_log("below: %s %d x %d", below_win ? "the lower screen" : "no lower screen", below_w, below_h);
    }
#endif
    below_there = below_win != nullptr;
}
void below_present() {
    static int shown_n = 0;
    if (!below_win || shown_n == below_n) return;
    shown_n = below_n;
    const Tex& t = below_tex[below_n & 1];
    if (!t.name) return;
    if (opt.dump_dir && cnt.presents % (uint64_t)opt.dump_every < 2) {
        static GLuint src = 0;
        if (!src) glCreateFramebuffers(1, &src);
        std::vector<uint8_t> px((size_t)t.w * (size_t)t.h * 4);
        glNamedFramebufferTexture(src, GL_COLOR_ATTACHMENT0, t.name, 0);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, src);
        glReadPixels(0, 0, t.w, t.h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        for (size_t i = 3; i < px.size(); i += 4) px[i] = 255;
        char name[64];
        std::snprintf(name, sizeof name, "/below_%06llu.png", (unsigned long long)(cnt.presents / (uint64_t)opt.dump_every * (uint64_t)opt.dump_every));
        write_png(std::string(opt.dump_dir) + name, t.w, t.h, px.data());
    }
    vkgl_present_below(below_win, below_w, below_h, t.name);
}

// WIIKIT_NODRAW=1: nothing is drawn, only cleared and shown: what the game costs without its pictures (a test; the screen stays empty)
const bool no_draw = std::getenv("WIIKIT_NODRAW") && std::getenv("WIIKIT_NODRAW")[0] == '1';
void draw_vk(uint8_t prim, uint8_t vflags, const uint8_t* pieces, uint32_t npieces, const VtxBlock& block, uint32_t at) {
    if (no_draw) { draw_base = -1; return; }
    int part = below_mark(bp[VIDEO_BELOW_MARK]);
    const ib::Draw* twice = again ? &ib_now.f.draws[ib_index] : nullptr;     // drawn before: its program is known
    if (!twice) draw_base = -1;
    else if (twice->base < 0) return;
    uint32_t n = 0;
    for (uint32_t i = 0, k; i < npieces; ++i) { std::memcpy(&k, pieces + 4 * (size_t)i, 4); n += k; }
    const uint32_t cull = bp[0x00] >> 14 & 3, cm = bp[0x41];
    if (!n || (prim < 0xA8 && cull == 3)) return;
    const int offx = s10(bp[0x59]) * 2, offy = s10(bp[0x59] >> 10) * 2;
    const int sx0 = std::max((int)(bp[0x20] >> 12 & 0x7FF) - offx, 0), sy0 = std::max((int)(bp[0x20] & 0x7FF) - offy, 0);
    const int sx1 = std::min((int)(bp[0x21] >> 12 & 0x7FF) - offx + 1, EFB_W), sy1 = std::min((int)(bp[0x21] & 0x7FF) - offy + 1, EFB_H);
    if (sx1 <= sx0 || sy1 <= sy0) return;
    const float wd = std::fabs(fx(0x101A)), ht = std::fabs(fx(0x101B)), s = (float)Q / 4;
    VkglDraw d{};
    d.view[0] = (fx(0x101D) - wd - (float)offx) * s; d.view[1] = (fx(0x101E) - ht - (float)offy) * s; d.view[2] = 2 * wd * s; d.view[3] = 2 * ht * s;
    if (!(d.view[2] > 0) || !(d.view[3] > 0)) return;
    d.cut[0] = px(sx0); d.cut[1] = px(sy0); d.cut[2] = px(sx1) - px(sx0); d.cut[3] = px(sy1) - px(sy0);

    float reach[4];
    if (bp[VIDEO_BELOW_MARK] & 16 && touch_there.load(std::memory_order_relaxed)) {
        below_reach(vflags, n, block.p + at, d.view, sx0, sy0, sx1, sy1, reach);
        const bool left = reach[2] < 200 && reach[1] > 330;                       // the one for seeking stands at the lower left
        if (left) { if (!again) prompt_seek = frame_no; return; }                 // (not drawn: in-between pictures leave it out too)
        const uint32_t img = bp[0x88];
        if (!again && n >= 3 && (img & 1023) == 255 && (img >> 10 & 1023) == 511 && (img >> 20 & 15) == 14) {
            float lo[2] = {9, 9}, hi[2] = {-9, -9};
            for (uint32_t i = 0; i < std::min(n, 4u); ++i) for (int k = 0; k < 2; ++k) {
                float t;
                std::memcpy(&t, block.p + at + i * (vflags & VTX_SMALL ? sizeof(SVtx) : sizeof(GVtx)) + (vflags & VTX_SMALL ? offsetof(SVtx, tc) : offsetof(GVtx, tc)) + 4 * (size_t)k, 4);
                lo[k] = std::min(lo[k], t); hi[k] = std::max(hi[k], t);
            }
            const int col = (int)std::floor((lo[0] + hi[0]) * 2), row = (int)std::floor((lo[1] + hi[1]) * 4);
            if (col >= 0 && col < 4 && row >= 0 && row < 5) prompt_act = frame_no * 32 + (uint64_t)(row * 4 + col + 1);
        }
        if (prompt_tell && !again) {
            static std::map<std::array<int, 5>, int> met;
            if (!met[{(int)reach[0] / 8, (int)reach[1] / 8, (int)(img & 0xFFFFFF), (int)(prompt_act.load() % 32), 0}]++)
                rt_log("prompt: frame %llu at %.0f,%.0f..%.0f,%.0f, picture %u x %u form %u; act %d", (unsigned long long)frame_no, reach[0], reach[1], reach[2], reach[3], (img & 1023) + 1, (img >> 10 & 1023) + 1, img >> 20 & 15, (int)(prompt_act.load() % 32));
        }
    }
    if (part) {
        below_reach(vflags, n, block.p + at, d.view, sx0, sy0, sx1, sy1, reach);
        if (bp[VIDEO_BELOW_MARK] & 8 && reach[2] - reach[0] > 600 && reach[3] - reach[1] > 400) part = 0;      // the picture put back
        if (part && again) return;
    }
    const bool has_alpha = (bp[0x43] & 7) == 1;
    const bool two_alphas = cm & 1 && !(cm >> 11 & 1) && (bp[0x42] >> 8 & 1) &&
                            ((cm >> 8 & 7) == 4 || (cm >> 8 & 7) == 5 || (cm >> 5 & 7) == 4 || (cm >> 5 & 7) == 5);
    if (twice) d.prog = twice->prog;
    else {
        cnt.two_alphas += two_alphas && has_alpha && (cm >> 4 & 1);
        cnt.logic += !(cm & 1) && (cm >> 1 & 1) && (cm >> 12 & 15) != 3 && (cm >> 12 & 15) != 5;
        static uint8_t flags = 0xFF;
        static GLuint prog = 0;
        const uint8_t fl = vflags & (uint8_t)~VTX_SMALL;
        const uint32_t bp42 = bp[0x42];
        const bool give_up = two_alphas && !g_gles.dual_source;                      // as draw() has it
        if (give_up) { bp[0x42] &= ~0x100u; vk_prog = true; }
        if (vk_prog || flags != fl) { prog = program_for(fl); flags = fl; vk_prog = give_up; }
        bp[0x42] = bp42;
        d.prog = prog;
        ++cnt.draws;
        draw_base = 0;                                 // drawn
        if (fade_wish) {                               // WIIKIT_CAPTURE_FADE
            if (!(cm & 0x18) && (bp[0x40] & 0x11) == 0x11) fade_dark = true;
            else if (fade_dark && cm & 8 && (bp[0x40] & 15) == 5) fade_verts += n;
        }
    }
    draw_prog = d.prog;
    if (below_on) {
        below_turn(part);
        if (part) below_note(reach);
    }
    scene_drawn |= !part && xf[0x1026] == 0;
    if ((pass_log == (int)frame_no || (pass_log == -2 && bp[VIDEO_SHOT_MARK])) && !again) {         // WIIKIT_PASSLOG=FRAME: every draw of it, and every copy: what is an effect, what the scene
        const size_t vsz = vflags & VTX_SMALL ? sizeof(SVtx) : sizeof(GVtx);
        float lo[2] = {1e9f, 1e9f}, hi[2] = {-1e9f, -1e9f};
        const bool ortho = xf[0x1026] != 0;
        if (ortho) for (uint32_t i = 0; i < n; ++i) {
            const float* q = (const float*)(block.p + at + i * vsz);
            for (int r = 0; r < 2; ++r) {
                const float e = fx(r * 4u) * q[0] + fx(r * 4u + 1) * q[1] + fx(r * 4u + 2) * q[2] + fx(r * 4u + 3);
                const float c = e * fx(0x1020 + 2 * (uint32_t)r) + fx(0x1021 + 2 * (uint32_t)r), p = r ? d.view[1] + d.view[3] * (1 - c) / 2 : d.view[0] + d.view[2] * (c + 1) / 2;
                lo[r] = std::min(lo[r], p / s); hi[r] = std::max(hi[r], p / s);
            }
        }
        std::string from;
        for (int m = 0; m < 8; ++m) if (used_maps() >> m & 1) { char t[24]; std::snprintf(t, sizeof t, map_src[m] >> 32 ? " E%06X" : " t%u", (unsigned)map_src[m]); from += t; }
        rt_log("passlog draw: %s prim %02X verts %u at %.0f,%.0f..%.0f,%.0f cut %d,%d..%d,%d cmode %05X zmode %02X stages %u mark %u from%s", ortho ? "flat" : "scene", prim, n,
               ortho ? lo[0] : 0, ortho ? lo[1] : 0, ortho ? hi[0] : 0, ortho ? hi[1] : 0, sx0, sy0, sx1, sy1, cm, bp[0x40], (bp[0] >> 10 & 15) + 1, bp[VIDEO_BELOW_MARK], from.c_str());
        if (!ortho) rt_log("passlog view: x %.4f %.4f y %.4f, shape %.4f, %.0f wide", fx(0x1020), fx(0x1021), fx(0x1022), fx(0x1022) / fx(0x1020), std::fabs(d.view[2]) / s);
    }
    // WIIKIT_WIDE: what is drawn flat (text, signs) keeps its shape, in the middle; what goes over the whole width (fades, filters) or shows
    // a copy of the picture stays as wide as the picture, which the game itself draws wider
    static const bool flat_as_is = std::getenv("WIIKIT_WIDEFLAT") && *std::getenv("WIIKIT_WIDEFLAT") == '0';
    const float wide = video_wide(), squeeze = wide > 0 && !flat_as_is ? 16.0f / 9 / wide : 1;
    // WIIKIT_WIDEFAULT=1: a fault put in on purpose, to prove the test: at 20:9 what lies wholly beside the old picture is left out
    static const bool fault = std::getenv("WIIKIT_WIDEFAULT") != nullptr;
    if (fault && std::fabs(squeeze - 0.8f) < 0.01f && xf[0x1026] == 0 && std::fabs(d.view[2]) / s > 600) {
        const size_t vsz = vflags & VTX_SMALL ? sizeof(SVtx) : sizeof(GVtx), mo = vflags & VTX_SMALL ? offsetof(SVtx, mtx) : offsetof(GVtx, mtx);
        bool left = true, right = true;
        for (uint32_t i = 0; i < n && (left || right); ++i) {
            const uint8_t* v = (const uint8_t*)(block.p + at) + i * vsz; const float* q = (const float*)v; const uint32_t m = v[mo] * 4u;
            const float e = fx(m) * q[0] + fx(m + 1) * q[1] + fx(m + 2) * q[2] + fx(m + 3), z = fx(m + 8) * q[0] + fx(m + 9) * q[1] + fx(m + 10) * q[2] + fx(m + 11);
            const float x = e * fx(0x1020) + z * fx(0x1021); left &= x < 0.8f * z; right &= x > -0.8f * z;      // (w is -z)
        }
        if (left || right) return;
    }
    static const bool no_signs = std::getenv("TLS_WIDENOSIGNS") != nullptr;      // tests: the scene alone
    if (no_signs && xf[0x1026] != 0 && fx(0x1022) < 0 && std::fabs(d.view[2]) / s > 600) {
        bool copied = false;
        for (int m = 0; m < 8; ++m) copied |= (used_maps() >> m & 1) && map_src[m] >> 32;
        if (!copied) return;
    }
    bool squeezed = false, own = false, sides = false; uint32_t flat_was[2], flat_now[2]; float by = 1, to_side = 0;
    auto narrow = [&](float f, float a) {              // x: times f, and a to the side
        squeezed = true; by = f; to_side = a; vk_rest = true;
        for (int i = 0; i < 2; ++i) { flat_was[i] = xf[0x1020 + i]; const float v = fx(0x1020u + (uint32_t)i) * f + (i ? a : 0); std::memcpy(&flat_now[i], &v, 4); xf[0x1020 + i] = flat_now[i]; }
    };
    static std::vector<uint8_t> wide_own;
    // What the port marked for an edge (VIDEO_EDGE_*) is moved there as well, with the area it is cut to. Before its second copy a thing that draws
    // apart is left as 16:9 has it: the shape comes with the finished piece.
    const uint32_t mark = squeeze != 1 ? bp[VIDEO_BELOW_MARK] : 0;
    const bool apart = mark & VIDEO_EDGE_APART && below_copies < 2;
    const float aside = mark & VIDEO_EDGE_LEFT ? squeeze - 1 : mark & VIDEO_EDGE_RIGHT ? 1 - squeeze : 0;
    if (apart) {
        const float shape = xf[0x1026] == 0 ? fx(0x1022) / fx(0x1020) * squeeze : 0;
        if (std::fabs(shape - 16.0f / 9) < 0.02f || std::fabs(shape - 16.0f / 9 * 448 / 480) < 0.02f) {
            narrow(1 / squeeze, 0);
        }
    } else if (squeeze != 1 && !part && xf[0x1026] != 0 && std::fabs(d.view[2]) / s > 600 && !light_sees()) {
        const size_t vsz = vflags & VTX_SMALL ? sizeof(SVtx) : sizeof(GVtx), mo = vflags & VTX_SMALL ? offsetof(SVtx, mtx) : offsetof(GVtx, mtx);
        float lo = 1e9f, hi = -1e9f;
        if (aside != 0 && bp[VIDEO_SHOT_MARK]) shot_moved(aside, squeeze, vsz, n, block.p + at);
        for (uint32_t i = 0; i < n; ++i) {
            const float* q = (const float*)(block.p + at + i * vsz); const uint32_t m = *(block.p + at + i * vsz + mo) * 4u;
            const float e = fx(m) * q[0] + fx(m + 1) * q[1] + fx(m + 2) * q[2] + fx(m + 3), c = e * fx(0x1020) + fx(0x1021);
            lo = std::min(lo, c); hi = std::max(hi, c);
        }
        bool copied = false;
        for (int m = 0; m < 8; ++m) copied |= (used_maps() >> m & 1) && map_src[m] >> 32;
        // a film (THP: brightness at full size and two colours at half, each a picture of 8 bits): recorded at 16:9, so it keeps that, black at the sides
        bool film = !copied && used_maps() == 7;
        for (uint32_t m = 0, w = (bp[0x88] & 1023) + 1; film && m < 3; ++m) film = (bp[0x88 + m] >> 20 & 15) == 1 && (bp[0x88 + m] & 1023) + 1 == (m ? w / 2 : w);
        // one still picture over the whole screen (the page about the wrist strap): made for 16:9 as well. What is smaller is a fade or a shade, stretched unseen
        if (!film && !copied && n == 4 && used_maps() == 1) if (auto it = texs.find((uint32_t)map_src[0]); it != texs.end() && it->second.w >= 1024 && it->second.h >= 512) film = true;
        static bool told_film = false;
        if (film && !told_film) { told_film = true; rt_log("wide: a film or a still picture, %.2f..%.2f of the width", lo, hi); }
        const bool cut = (float)d.cut[0] > d.view[0] + 2 || (float)(d.cut[0] + d.cut[2]) < d.view[0] + d.view[2] - 2;      // to less than the whole width: a list, a long line
        if ((!copied || aside != 0) && (film || cut || !(lo < -0.97f && hi > 0.97f))) {
            narrow(squeeze, aside);
            if (film && !cut && lo < -0.97f && hi > 0.97f) sides = true;
            if (cut) {
                const float mid = d.view[0] + d.view[2] / 2, to = mid + aside * d.view[2] / 2;
                const int a = std::max((int)std::floor(to + ((float)d.cut[0] - mid) * squeeze), 0), b = std::min((int)std::ceil(to + ((float)(d.cut[0] + d.cut[2]) - mid) * squeeze), px(EFB_W));
                static int told = 0; if (told < 20) { ++told; rt_log("wide: a flat thing cut to %d..%d, now %d..%d, mark %u", d.cut[0], d.cut[0] + d.cut[2], a, b, mark); }
                d.cut[0] = a; d.cut[2] = std::max(b - a, 0);
            }
        } else if (!copied && !film && prim == 0x80 && n > 4) own = true;      // perhaps smaller things in it, too: below, when its vertices are known
        static const bool tell = std::getenv("TLS_WIDETELL") != nullptr;      // tests: which pictures are as wide as the screen
        if (tell && !squeezed && !copied && used_maps() && n <= 8) {
            static std::set<uint32_t> met;
            for (int m = 0; m < 8; ++m) if (used_maps() >> m & 1) if (auto it = texs.find((uint32_t)map_src[m]); it != texs.end() && met.insert((uint32_t)map_src[m]).second)
                rt_log("wide: full width, map %d, %dx%d, verts %u, frame %llu", m, it->second.w, it->second.h, n, (unsigned long long)frame_no);
        }
    }
    // a view in depth that did not ask for the shape (the menu's own camera: still 16:9) gets its width here
    if (!apart && squeeze != 1 && xf[0x1026] == 0 && std::fabs(d.view[2]) / s > 600 && (std::fabs(fx(0x1022) / fx(0x1020) - 16.0f / 9) < 0.02f || std::fabs(fx(0x1022) / fx(0x1020) - 16.0f / 9 * 448 / 480) < 0.02f)) {
        narrow(squeeze, 0);
    }
    if (twice) ib::apply(xf, *twice, ib_now.f, ib_old.f, ib_res, ib_undo, xf_touch);
    if (squeezed && twice && (xf[0x1020] != flat_now[0] || xf[0x1021] != flat_now[1]))      // the in-between picture's own projection, as the game gave it
        for (int i = 0; i < 2; ++i) { const float v = fx(0x1020u + (uint32_t)i) * by + (i ? to_side : 0); std::memcpy(&xf[0x1020 + i], &v, 4); }
    if (!vkgl_passing(efb_fbo)) {
        VkglPass c = look_ahead();
        const bool moves = twice && twice->match >= 0 && twice->mesh != ib_old.f.draws[(size_t)twice->match].mesh;
        if (!vk_lean) c.deep = c.test;
        else if (c.known && !moves) paints_over(prim, n, (const float*)(block.p + at), vflags & VTX_SMALL ? sizeof(SVtx) : sizeof(GVtx), d, has_alpha, c.over);
        vkgl_expect(c);
    }
    static uint32_t sent[GLES_XF_WORDS];               // XF memory as the last draw got it: the game writes much of it again as it was
    static bool sent_mat = false, sent_rest = false;
    if (vkgl_uniform_room()) { vk_mat = vk_rest = vk_ps = true; ps_valid = sent_mat = sent_rest = false; }
    if (vk_whole) { vk_mat = vk_rest = vk_mat | vk_rest; if (vk_mat) sent_mat = sent_rest = false; }
    auto send = [&](bool& due, bool& known, int which, uint32_t from, uint32_t to) {
        if (!due) return;
        due = false;
        bool same = known;
        for (const GlesXfPart& p : GLES_XF)
            if (p.at >= from && p.at < to && (!same || std::memcmp(sent + p.at, &xf[p.from], (p.to - p.from) * 4))) {
                same = false;
                std::memcpy(sent + p.at, &xf[p.from], (p.to - p.from) * 4);
            }
        if (!same) std::memcpy(vkgl_uniform(which, (to - from) * 4), sent + from, (to - from) * 4);
        known = true;
    };
    send(vk_mat, sent_mat, 2, 0, VKGL_MATRIX_WORDS);
    send(vk_rest, sent_rest, 0, VKGL_MATRIX_WORDS, GLES_XF_WORDS);
    if (vk_ps) {
        PSUniforms u;
        ps_fill(u);
        if (!ps_valid || std::memcmp(&u, &ps_last, sizeof u)) { std::memcpy(vkgl_uniform(1, sizeof u), &u, sizeof u); ps_last = u; ps_valid = true; }
        vk_ps = false;
    }
    if (twice) ib::undo(xf, ib_undo, xf_touch);
    if (squeezed) { xf[0x1020] = flat_was[0]; xf[0x1021] = flat_was[1]; vk_rest = true; }
    if (vkgl_textures_stale() || vk_tex) {
        const uint32_t used = used_maps();
        GLuint name[8] = {};
        uint32_t mode[8][2] = {};
        for (int m = 0; m < 8; ++m) {
            if (!(used >> m & 1)) continue;
            if (map_src[m] >> 32) name[m] = efb_copy_name((uint32_t)map_src[m]);
            const int off = (m & 3) + (m >= 4 ? 0x20 : 0);
            mode[m][0] = bp[0x80 + off];
            mode[m][1] = bp[0x84 + off];
            if (map_src[m] >> 32) continue;
            auto it = texs.find((uint32_t)map_src[m]);
            if (it == texs.end()) continue;
            name[m] = it->second.name;
            if (it->second.hd.file >= 0) hd_bind(it->first, it->second, name[m], mode[m]);
        }
        vkgl_textures(name, mode);
        vk_tex = false;
    }
    bool bent = false;                                 // vertices of its own the second time
    if (twice && twice->match >= 0 && twice->mesh != ib_old.f.draws[(size_t)twice->match].mesh)
        bent = ib::bend(*twice, ib_old.f.draws[(size_t)twice->match], prim, ib_bent);
    ibs.bent += bent;
    d.fbo = efb_fbo;
    d.prim = prim;
    d.small = !bent && vflags & VTX_SMALL;
    if (own) {
        // one draw with a full width's fade and smaller things (the shop: the dark and the bar of the chosen line): those keep their shape
        const uint8_t* src = bent ? (const uint8_t*)ib_bent.data() : block.p + at;
        const size_t vsz = d.small ? sizeof(SVtx) : sizeof(GVtx), mo = d.small ? offsetof(SVtx, mtx) : offsetof(GVtx, mtx);
        own = false;
        for (uint32_t k = 0; k + 4 <= n; k += 4) {
            float c[4], l = 1e9f, h = -1e9f;
            const uint32_t m = src[k * vsz + mo] * 4u;
            if (fx(m) == 0) continue;
            for (uint32_t i = 0; i < 4; ++i) {
                const float* q = (const float*)(src + (k + i) * vsz);
                c[i] = (fx(m) * q[0] + fx(m + 1) * q[1] + fx(m + 2) * q[2] + fx(m + 3)) * fx(0x1020) + fx(0x1021); l = std::min(l, c[i]); h = std::max(h, c[i]);
            }
            if (l < -0.97f && h > 0.97f) continue;
            if (!own) { wide_own.assign(src, src + n * vsz); own = true; }
            for (uint32_t i = 0; i < 4; ++i) { float* q = (float*)(wide_own.data() + (k + i) * vsz); q[0] += c[i] * (squeeze - 1) / (fx(0x1020) * fx(m)); }
        }
    }
    d.has_alpha = has_alpha;
    d.cull = cull; d.zmode = bp[0x40]; d.cmode = cm; d.dstalpha = bp[0x42];
    d.counts = pieces; d.pieces = npieces; d.vertices = n;
    if (own) d.own = wide_own.data();
    else if (bent) d.own = ib_bent.data();
    else { d.block = &block; d.offset = at; }
    if (sides) {                                       // the same once before, over the whole width and mixed to black: what waits behind a film is not to be seen beside it
        const size_t vsz = d.small ? sizeof(SVtx) : sizeof(GVtx), mo = d.small ? offsetof(SVtx, mtx) : offsetof(GVtx, mtx);
        static std::vector<uint8_t> whole;
        const uint8_t* src = d.own ? (const uint8_t*)d.own : block.p + at;
        whole.assign(src, src + n * vsz);
        for (uint32_t i = 0; i < n; ++i) {
            float* q = (float*)(whole.data() + i * vsz); const uint32_t m = whole[i * vsz + mo] * 4u;
            if (fx(m) != 0) q[0] += ((fx(m) * q[0] + fx(m + 1) * q[1] + fx(m + 2) * q[2] + fx(m + 3)) * fx(0x1020) + fx(0x1021)) * (1 / squeeze - 1) / (fx(0x1020) * fx(m));
        }
        VkglDraw k = d;
        k.own = whole.data(); k.block = nullptr; k.offset = 0;
        k.cmode = (cm & ~0xFE2u) | 1;
        vkgl_draw(k);
    }
    vkgl_draw(d);
}

// ---- some frames kept in a file, and drawn again ----------------------------------------------------
// WIIKIT_CAPTURE=SECONDS:FRAMES:FILE,... keeps FRAMES frames of the record from
// second SECONDS on, with the registers, the textures and the EFB copies they
// start from. WIIKIT_REPLAY=FILE draws such a file, no game running, and
// writes each frame (NNN.png) and the picture before it (NNN-between.png) into
// WIIKIT_REPLAY_OUT: the same input for two renderers, or two machines.
// The file holds the game's pictures: it stays where the game does.
//   'S' u32 scale (100h + quarters; before: whole), GxState                          the start
//   'T' u32 id, w, h, levels, RGBA8 of every level  a texture, before the piece that first uses it
//   'E' u32 address, w, h, scale, RGBA8             an EFB copy
//   'C' u8 cutscene, u32 bytes, the record          a piece of it
struct CaptureWish { double at; int frames; std::string file; };
std::deque<CaptureWish> cap_want;
FILE* cap_f = nullptr;
int cap_left = 0;
const uint8_t* cap_p = nullptr;                    // the piece being drawn: what is not in the file yet
std::unordered_set<uint32_t> cap_known;            // textures the file has, or uploads itself
bool replaying = false;
Clock::time_point cap_t0 = Clock::now();

void cap_put(const void* p, size_t n) { std::fwrite(p, 1, n, cap_f); }
void cap_put32(std::initializer_list<uint32_t> v) { for (uint32_t x : v) cap_put(&x, 4); }
void cap_image(const Tex& t, int levels) {
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    for (int l = 0; l < levels; ++l) {
        std::vector<uint8_t> px((size_t)std::max(1, t.w >> l) * std::max(1, t.h >> l) * 4);
        glGetTextureImage(t.name, l, GL_RGBA, GL_UNSIGNED_BYTE, (GLsizei)px.size(), px.data());
        cap_put(px.data(), px.size());
    }
}
void cap_texture(uint32_t id) {
    auto it = texs.find(id);
    if (it == texs.end() || !it->second.name || !cap_known.insert(id).second) return;
    const Tex& t = it->second;
    cap_put("T", 1);
    cap_put32({id, (uint32_t)t.w, (uint32_t)t.h, (uint32_t)t.levels});
    cap_image(t, t.levels);
}
void cap_piece(const uint8_t* end) {
    uint32_t n = (uint32_t)(end - cap_p);
    uint8_t scene = chunk_scene;
    if (n) {
        const std::vector<uint8_t> all = record_inline(cap_p, end);
        cap_put("C", 1);
        cap_put(&scene, 1);
        cap_put32({(uint32_t)all.size()});
        cap_put(all.data(), all.size());
    }
    cap_p = end;
}
void cap_frame(const uint8_t* p) {                 // a frame ends at p
    const uint32_t fading = std::exchange(fade_verts, 0);
    fade_dark = false;
    static bool asked = false;
    if (!asked) {
        asked = true;
        std::string e = std::getenv("WIIKIT_CAPTURE") ? std::getenv("WIIKIT_CAPTURE") : "";
        for (size_t at = 0; at < e.size();) {
            size_t end = std::min(e.find(',', at), e.size()), c1 = e.find(':', at), c2 = e.find(':', c1 + 1);
            if (c2 == std::string::npos || c2 > end) break;
            cap_want.push_back({std::atof(e.c_str() + at), std::atoi(e.c_str() + c1 + 1), e.substr(c2 + 1, end - c2 - 1)});
            at = end + 1;
        }
    }
    if (cap_f) {
        cap_piece(p);
        if (--cap_left > 0) return;
        long size = std::ftell(cap_f);
        std::fclose(cap_f);
        cap_f = nullptr;
        rt_log("video: captured: %.1f MB", (double)size / 1048576);
    }
    // WIIKIT_CAPTURE_FADE=FILES:FRAMES:PAUSE: by itself, fade-N.cap, when a figure is drawn twice (depth alone, then colours where the depth is
    // equal: one that fades), at most FILES of them, PAUSE seconds apart, each another figure
    static int files = 0, frames = 6, made = 0;
    static double pause = 5, last = -1e9;
    static const bool read = fade_wish && std::sscanf(fade_wish, "%d:%d:%lf", &files, &frames, &pause) > 0;
    const double now = std::chrono::duration<double>(Clock::now() - cap_t0).count();
    CaptureWish c;
    static std::vector<uint32_t> met;                      // as many corners as these: known already
    if (read && fading >= 200 && made < files && now - last >= pause && std::none_of(met.begin(), met.end(), [&](uint32_t m) { return fading * 20 > m * 19 && fading * 20 < m * 21; })) {
        last = now;
        met.push_back(fading);
        c = {now, frames, "fade-" + std::to_string(++made) + ".cap"};
        rt_log("video: a figure fades at %.1f s, %u corners", now, fading);
    } else if (cap_want.empty() || now < cap_want.front().at) return;
    else { c = cap_want.front(); cap_want.pop_front(); }
    cap_f = std::fopen(c.file.c_str(), "wb");
    if (!cap_f) { rt_log("video: cannot write %s", c.file.c_str()); return; }
    rt_log("video: capturing %d frames from frame %llu to %s", c.frames, (unsigned long long)cnt.frames, c.file.c_str());
    cap_left = c.frames;
    cap_known.clear();
    auto s = std::make_unique<GxState>();
    state_save(*s);
    cap_put("S", 1);
    cap_put32({0x100u + (uint32_t)Q});
    cap_put(s.get(), sizeof *s);
    for (uint64_t m : map_src) if (!(m >> 32)) cap_texture((uint32_t)m);
    for (auto& [addr, t] : efb_copies)
        if (t.name) { cap_put("E", 1); cap_put32({addr, (uint32_t)t.w, (uint32_t)t.h, 0x100u + (uint32_t)t.scale}); cap_image(t, 1); }
    cap_p = p;
}
std::string replay_out;
int replay_n = 0;
void replay_picture(const Tex& t, const char* what) {
    if (!t.name || replay_out.empty()) return;
    std::vector<uint8_t> px((size_t)t.w * t.h * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glGetTextureImage(t.name, 0, GL_RGBA, GL_UNSIGNED_BYTE, (GLsizei)px.size(), px.data());
    for (size_t i = 3; i < px.size(); i += 4) px[i] = 255;      // what the screen shows
    char name[40];
    std::snprintf(name, sizeof name, "/%03d%s.png", replay_n, what);
    write_png(replay_out + name, t.w, t.h, px.data());
}

// ---- the record -----------------------------------------------------------------------------------
const uint8_t* run_from = nullptr;                 // the chunk being drawn: where the frame's part of it starts
const Bytes* run_buf = nullptr;
template <class T> T rd(const uint8_t*& p) { T v; std::memcpy(&v, p, sizeof v); p += sizeof v; return v; }

// The EFB at its native size: the pixel at each native position's top-left
// sample of the scaled EFB (rows from the top, as the EFB copies read it).
void efb_readback() {
    int W = px(EFB_W), H = px(EFB_H);
    std::vector<uint8_t> pic((size_t)W * H * 4);
    std::vector<float> dz(g_es ? 0 : (size_t)W * H);
    std::vector<uint8_t> dc(g_es ? (size_t)W * H * 4 : 0);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, efb_fbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, pic.data());
    if (g_es) {                                                // ES reads back no depth: as colours, through a copy
        static Tex z;
        ensure_tex(z, W, H, 1);
        glDisable(GL_SCISSOR_TEST);
        copy_pass(z.name, W, H, 0, 0, false, 6, true, 0, false);
        glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, dc.data());
    } else glReadPixels(0, 0, W, H, GL_DEPTH_COMPONENT, GL_FLOAT, dz.data());
    std::lock_guard<std::mutex> lk(rb_mx);
    rb_argb->resize((size_t)EFB_W * EFB_H);
    rb_z->resize((size_t)EFB_W * EFB_H);
    for (int y = 0; y < EFB_H; ++y)
        for (int x = 0; x < EFB_W; ++x) {
            size_t s = (size_t)px(y) * W + (size_t)px(x), d = (size_t)y * EFB_W + x;
            const uint8_t* c = &pic[s * 4];
            (*rb_argb)[d] = (uint32_t)c[3] << 24 | (uint32_t)c[0] << 16 | (uint32_t)c[1] << 8 | c[2];
            (*rb_z)[d] = g_es ? (uint32_t)dc[s * 4] << 16 | (uint32_t)dc[s * 4 + 1] << 8 | dc[s * 4 + 2]
                              : (uint32_t)(std::clamp(dz[s], 0.0f, 1.0f) * 16777215.0f);
        }
    rb_ready = true;
    rb_cv.notify_all();
}

// An EFB copy to texture at its native size: the top-left sample of each
// native pixel of the scaled copy (rows from the top, as it was copied).
void copy_readback(uint32_t addr) {
    std::lock_guard<std::mutex> lk(rb_mx);
    rb_rgba->assign((size_t)rb_w * rb_h * 4, 0);
    auto it = efb_copies.find(addr);
    if (it != efb_copies.end() && it->second.name) {
        const Tex& t = it->second;
        std::vector<uint8_t> px((size_t)t.w * t.h * 4);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glGetTextureImage(t.name, 0, GL_RGBA, GL_UNSIGNED_BYTE, (GLsizei)px.size(), px.data());
        for (int y = 0; y < rb_h && y * t.scale / 4 < t.h; ++y)
            for (int x = 0; x < rb_w && x * t.scale / 4 < t.w; ++x)
                std::memcpy(&(*rb_rgba)[((size_t)y * rb_w + x) * 4], &px[((size_t)(y * t.scale / 4) * t.w + (size_t)(x * t.scale / 4)) * 4], 4);
    }
    rb_ready = true;
    rb_cv.notify_all();
}

// Several: made small on the GPU, all of them on their way, one wait.
void copies_readback(VideoCopies& job) {
    struct Way { GLuint tex = 0, pbo = 0; uint8_t* p = nullptr; };
    static std::vector<Way> ways;                      // each as large as a copy can be
    static GLuint src = 0, dst = 0;
    std::vector<VideoCopy>* const rb_all = &job.all;
    GLint was = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &was);
    const GLboolean cut = glIsEnabled(GL_SCISSOR_TEST);
    glDisable(GL_SCISSOR_TEST);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    if (!src) { glCreateFramebuffers(1, &src); glCreateFramebuffers(1, &dst); }
    std::vector<std::pair<int, int>> got(rb_all->size());
    size_t n = 0;
    for (size_t k = 0; k < rb_all->size(); ++k) {
        VideoCopy& o = (*rb_all)[k];
        o.rgba.assign((size_t)o.w * o.h * 4, 0);
        auto it = efb_copies.find(o.addr);
        if (it == efb_copies.end() || !it->second.name || o.w > EFB_W || o.h > EFB_H) continue;
        const Tex& t = it->second;
        const int w = std::min(o.w, t.w * 4 / t.scale), h = std::min(o.h, t.h * 4 / t.scale);
        if (w <= 0 || h <= 0) continue;
        if (k >= ways.size()) ways.resize(k + 1);
        Way& y = ways[k];
        if (!y.tex) {
            const GLbitfield map = GL_MAP_READ_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
            const GLsizeiptr size = (GLsizeiptr)EFB_W * EFB_H * 4;
            glCreateTextures(GL_TEXTURE_2D, 1, &y.tex);
            glTextureStorage2D(y.tex, 1, GL_RGBA8, EFB_W, EFB_H);
            glCreateBuffers(1, &y.pbo);
            glNamedBufferStorage(y.pbo, size, nullptr, map);
            y.p = static_cast<uint8_t*>(glMapNamedBufferRange(y.pbo, 0, size, map));
        }
        glNamedFramebufferTexture(src, GL_COLOR_ATTACHMENT0, t.name, 0);
        glNamedFramebufferTexture(dst, GL_COLOR_ATTACHMENT0, y.tex, 0);
        glBlitNamedFramebuffer(src, dst, 0, 0, w * t.scale / 4, h * t.scale / 4, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, dst);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, y.pbo);
        glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        got[k] = {w, h};
        ++n;
    }
    if (n) {
        uint8_t one[4];
        if (g_vk) glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, one);     // waits for all recorded before it, and for nothing else
        else glFinish();
    }
    for (size_t k = 0; k < got.size(); ++k)
        for (int y = 0; y < got[k].second; ++y)
            std::memcpy(&(*rb_all)[k].rgba[(size_t)y * (*rb_all)[k].w * 4], ways[k].p + (size_t)y * got[k].first * 4, (size_t)got[k].first * 4);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)was);
    if (cut) glEnable(GL_SCISSOR_TEST);
    { std::lock_guard<std::mutex> lk(job.mx); job.ready = true; }
    job.cv.notify_all();
}

// An EFB at the internal resolution of now.
void make_efb(GLuint& fbo, GLuint& col, GLuint& dep) {
    glCreateTextures(GL_TEXTURE_2D, 1, &col);
    glTextureStorage2D(col, 1, GL_RGBA8, px(EFB_W), px(EFB_H));
    glCreateTextures(GL_TEXTURE_2D, 1, &dep);
    glTextureStorage2D(dep, 1, GL_DEPTH_COMPONENT32F, px(EFB_W), px(EFB_H));
    for (GLuint t : {col, dep}) {
        glTextureParameteri(t, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTextureParameteri(t, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    glCreateFramebuffers(1, &fbo);
    glNamedFramebufferTexture(fbo, GL_COLOR_ATTACHMENT0, col, 0);
    glNamedFramebufferTexture(fbo, GL_DEPTH_ATTACHMENT, dep, 0);
}

// Another internal resolution, between two frames: what the EFB holds goes
// along. Copies made before keep their size (they are sampled 0..1).
void set_scale(int n) {
    if (n == Q) return;
    GLuint fbo = efb_fbo, col = efb_col, dep = efb_dep;
    const int was_w = px(EFB_W), was_h = px(EFB_H);
    Q = n;
    make_efb(efb_fbo, efb_col, efb_dep);
    glDisable(GL_SCISSOR_TEST);
    glBlitNamedFramebuffer(fbo, efb_fbo, 0, 0, was_w, was_h, 0, 0, px(EFB_W), px(EFB_H), GL_COLOR_BUFFER_BIT, GL_NEAREST);
    // The depth is as the frame's last copy cleared it: the Adreno cannot stretch one, and it would hold anything.
    glBindFramebuffer(GL_FRAMEBUFFER, efb_fbo);
    glDepthMask(GL_TRUE);
    glClearDepth((bp[0x51] & 0xFFFFFF) / 16777215.0);
    glClear(GL_DEPTH_BUFFER_BIT);
    glDeleteFramebuffers(1, &fbo);
    for (GLuint t : {col, dep}) glDeleteTextures(1, &t);
    if (mid_fbo) {                                     // made anew when next needed
        glDeleteFramebuffers(1, &mid_fbo);
        for (GLuint t : {mid_col, mid_dep}) glDeleteTextures(1, &t);
        mid_fbo = mid_col = mid_dep = 0;
    }
    rt_log("video: internal resolution x%g (EFB %d x %d) from frame %llu", Q / 4.0, px(EFB_W), px(EFB_H), (unsigned long long)frame_no);
}

// ---- in-between frames: recording, and drawing again --------------------------------------------
void ib_capture(uint8_t prim, uint8_t vflags, const uint8_t* pieces, uint32_t npieces, const uint8_t* vtx) {
    ib::Draw d;
    d.prog = draw_prog;
    d.base = draw_base;
    d.counts = pieces;
    d.vtx = vtx;
    d.npieces = npieces;
    d.small = vflags & VTX_SMALL;
    d.pass = (uint16_t)std::min<size_t>(ib_now.f.to_texture.size(), 0xFFFF);
    d.ortho = xf[0x1026] != 0;
    if (draw_base < 0) { d.ortho = true; d.pass = 0xFFFF; ib_now.f.draws.push_back(d); return; }   // nothing drawn
    ib_now.scene_seen |= !d.ortho;
    if (ib_reuse) {
        const int ox = s10(bp[0x59]) * 2, oy = s10(bp[0x59] >> 10) * 2;
        int* r = ib_now.reach;
        r[0] = std::min(r[0], (int)(bp[0x20] >> 12 & 0x7FF) - ox); r[1] = std::min(r[1], (int)(bp[0x20] & 0x7FF) - oy);
        r[2] = std::max(r[2], (int)(bp[0x21] >> 12 & 0x7FF) - ox + 1); r[3] = std::max(r[3], (int)(bp[0x21] & 0x7FF) - oy + 1);
    }
    std::memcpy(d.proj, &xf[0x1020], sizeof d.proj);
    uint32_t ntg = std::min<uint32_t>(xf[0x103F] & 15, 8), tgs = 0, scroll = 0, seen = 0;
    for (uint32_t i = 0; i < ntg; ++i) {
        uint32_t tg = xf[0x1040 + i], src = tg >> 7 & 31;
        if ((tg >> 4 & 7) != 0) continue;
        tgs |= 1u << i;
        if (src >= 5 && src <= 12) scroll |= 1u << i;
        if (xf[0x1012] & 1) { d.post |= 7ull << (xf[0x1050 + i] & 63); if (src == 0 && (tg & 6) == 6 && !(xf[0x1050 + i] & 0x100)) seen |= 1u << i; }
    }
    uint64_t kept_post = 0;                            // looked up in any other way
    const size_t vsz = vtx_bytes(vflags), at_mtx = d.small ? offsetof(SVtx, mtx) : offsetof(GVtx, mtx);   // pos is first in both
    auto use = [&](const uint8_t* v) {
        const uint8_t* mtx = v + at_mtx;
        d.mats |= 1ull << (mtx[0] & 63);
        d.nrows |= 7u << (mtx[0] & 31);
        for (uint32_t t = tgs; t; t &= t - 1) {
            int i = __builtin_ctz(t);
            d.rows |= 7ull << (mtx[1 + i] & 63);
            if (scroll >> i & 1) d.wrap |= 7ull << (mtx[1 + i] & 63);
            (seen >> i & 1 && mtx[1 + i] == mtx[0] ? d.seen_post : kept_post) |= 7ull << (xf[0x1050 + i] & 63);
        }
    };
    // its vertices: which matrices they use, and a few of them as its name
    uint64_t h = ib::mix((uint64_t)prim << 8 | vflags, npieces);
    const uint8_t* first = nullptr;
    uint32_t every = std::max(1u, npieces / 8);
    for (uint32_t i = 0; i < npieces; ++i) {
        uint32_t n;
        std::memcpy(&n, pieces + 4 * (size_t)i, 4);
        const uint8_t* v = vtx;
        vtx += (size_t)n * vsz;
        if (!n) continue;
        if (!first) first = v;
        d.verts += n;
        if (vflags & VTX_MTX) for (uint32_t k = 0; k < n; ++k) use(v + k * vsz);
        else if (first == v) use(v);
        if (i % every) continue;
        for (uint32_t k = 0, samples = npieces == 1 ? 12 : 2; k < samples; ++k) {
            const uint8_t* g = v + (uint64_t)k * (n - 1) / (samples - 1) * vsz;
            uint64_t w[2];
            std::memcpy(w, g, 8);
            w[1] = 0;
            std::memcpy(&w[1], g + 8, 4);
            h = ib::mix(ib::mix(h, w[0]), w[1]);
        }
    }
    if (!first) { d.ortho = true; d.pass = 0xFFFF; d.base = -1; ib_now.f.draws.push_back(d); return; }
    ib::each_bit(d.mats, [&](int m) { d.rows |= 7ull << m; });
    for (uint32_t j = 0; j < (xf[0x1009] & 3) && j < 2; ++j)
        for (uint32_t c : {xf[0x100E + j], xf[0x1010 + j]})
            if (c >> 1 & 1) d.lights |= (uint8_t)((c >> 2 & 15) | (c >> 11 & 15) << 4);
    uint64_t s = ib::mix((uint64_t)draw_prog << 32 | d.verts, (uint64_t)prim << 8 | vflags);
    s = ib::mix(s, (uint64_t)(bp[0x40] & 0x1F) << 32 | bp[0x41]);
    s = ib::mix(s, (uint64_t)xf[0x101A] << 32 | xf[0x101B]);
    s = ib::mix(s, d.ortho);
    uint32_t used = used_maps();
    for (int m = 0; m < 8; ++m)
        if (used >> m & 1) { s = ib::mix(s, map_src[m] >> 32 ? 1ull << 40 | (uint64_t)m : map_src[m]); 
            if (map_src[m] >> 32)                      // the last pass of this frame that made it
                for (size_t k = ib_now.f.copied.size(); k-- > 0;) if (ib_now.f.copied[k] == (uint32_t)map_src[m]) { if (k < 64) d.reads |= 1ull << k; break; }
        }
    d.shape = s;
    d.mesh = ib::mix(s, h);
    uint32_t pm = (first[at_mtx] & 63) * 4u;
    float at[3];
    std::memcpy(at, first, sizeof at);
    for (int r = 0; r < 3; ++r)
        d.eye[r] = fx(pm + (uint32_t)r * 4) * at[0] + fx(pm + (uint32_t)r * 4 + 1) * at[1] +
                   fx(pm + (uint32_t)r * 4 + 2) * at[2] + fx(pm + (uint32_t)r * 4 + 3);
    d.seen_post &= ~kept_post;
    ib::capture(ib_now.f, d, xf);
    ib_now.f.draws.push_back(d);
}

void run(const uint8_t* p, const uint8_t* end);

// The passes the picture between leaves out, their copies being the frame's own: those drawn flat into a texture that has
// stayed; copies of the picture that only those read; and never one whose traces the next pass would be missing.
uint64_t ib_choose() {
    const size_t n = std::min<size_t>(ib_now.notes.size(), 64);
    if (!ib_reuse || n != std::min<size_t>(ib_now.f.to_texture.size(), 64)) return 0;
    struct P { uint32_t draws = 0; bool flat = true, covers = false, ok = false; uint64_t readers = 0; bool read_late = false; } p[64];
    size_t scene = n;
    for (const ib::Draw& d : ib_now.f.draws) {
        if (d.pass >= n) continue;
        P& q = p[d.pass];
        if (!q.draws++) q.covers = d.ortho && d.verts == 4;
        q.flat &= d.ortho;
        if (!d.ortho) scene = std::min(scene, (size_t)d.pass);
        ib::each_bit(d.reads, [&](int k) { p[k].readers |= 1ull << d.pass; });
    }
    for (const ib::Draw& d : ib_now.f.draws) if (d.pass >= n && d.pass != 0xFFFF) ib::each_bit(d.reads, [&](int k) { p[k].read_late = true; });
    for (size_t k = 0; k < n; ++k) p[k].ok = ib_now.notes[k].made && p[k].flat && ib_now.notes[k].within && (!p[k].draws || (k < scene ? ib_reuse & 1 : ib_now.notes[k].area <= 160 * 112 ? ib_reuse & 2 : ib_reuse & 4));
    auto traces = [&](size_t k) {                      // the pass before was left out, and what it had drawn would still be there
        for (; k > 0 && p[k - 1].ok && !ib_now.notes[k - 1].clear; --k) if (p[k - 1].draws) return true;
        return false;
    };
    auto all_ok = [&](uint64_t m) { bool yes = m != 0; ib::each_bit(m, [&](int k) { yes &= p[k].ok; }); return yes; };
    for (bool more = true; more;) {
        more = false;
        for (size_t k = 0; k < n; ++k) {
            if (!p[k].ok) continue;
            bool ok = true;
            if (!p[k].draws && !traces(k)) ok = !p[k].read_late && all_ok(p[k].readers);
            if (ok && !ib_now.notes[k].clear && (p[k].draws || traces(k))) ok = k + 1 < n && (p[k + 1].ok || (p[k + 1].draws && p[k + 1].covers));
            if (!ok) { p[k].ok = false; more = true; }
        }
    }
    uint64_t m = 0;
    for (size_t k = 0; k < n; ++k) m |= (uint64_t)p[k].ok << k;
    return m;
}

void ib_draw_again() {
    static GxState after;
    ib_skip = g_vk ? ib_choose() : 0;
    ib_pass = 0;
    ib_real.clear();
    ib_res.refit |= ib_skip;                           // what looks something up there finds it as this frame has it
    GpuScope gpu(1);
    if (g_vk) { vkgl_submit(0); vkgl_kind(1); }        // the frame itself: off to the chip meanwhile
    if (!mid_fbo) {
        make_efb(mid_fbo, mid_col, mid_dep);
        glBlitNamedFramebuffer(efb_fbo, mid_fbo, 0, 0, px(EFB_W), px(EFB_H), 0, 0, px(EFB_W), px(EFB_H),
                               GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT, GL_NEAREST);
    }
    state_save(after);
    state_load(ib_now.start);
    auto swap_efb = [] { std::swap(efb_fbo, mid_fbo); std::swap(efb_col, mid_col); std::swap(efb_dep, mid_dep); };
    swap_efb();
    again = true;
    ib_index = 0;
    for (const Span& s : ib_now.spans) run(s.buf->data() + s.a, s.buf->data() + s.b);
    again = false;
    swap_efb();
    state_load(after);
    if (g_vk) { vkgl_submit(1); vkgl_kind(0); }
    // the ring's quarters were read again: free only after these draws
    for (GLsync& f : vbo_fence)
        if (f) { glDeleteSync(f); f = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0); }
}

// The game comes first: with its next frame waiting already, the in-between
// is left out, before the game has to wait for the renderer.
// Or before it would come to that: the renderer's work for a frame of the
// game's and for the picture between, both as they have been lately, must fit
// in the frame's time (two retraces, 33.4 ms), with something to spare.
// WIIKIT_IBSKIP=N: every Nth in-between left out, as if there were no time (tests what follows one)
const int ib_test_skip = std::getenv("WIIKIT_IBSKIP") ? std::atoi(std::getenv("WIIKIT_IBSKIP")) : 0;
// WIIKIT_IBFORCE=1: none left out for want of time, the game waits instead. For
// recordings of how they look (with WIIKIT_RECORD_EACH=1), not for playing.
const bool ib_force = std::getenv("WIIKIT_IBFORCE") && std::getenv("WIIKIT_IBFORCE")[0] == '1';
// Vulkan, being tried (WIIKIT_VKTRY, the sum of): 1: a frame goes to the chip in parts, so that it starts while the rest
// is recorded; 2: waiting for the chip is not taken for the renderer's work; 4: the chip's own time for both pictures must
// fit; 16: copies out of the picture as up to 0.7; 8: the renderer hands the pictures to the screen itself, as up to 0.6 (now a thread does: vkgl.cpp, Hand). WIIKIT_VKALT=FROM,EVERY: with and without in turns of EVERY seconds, for both in one run and one place.
// 32: XF memory whole for every draw that touches it, as up to 0.7
const int vk_try_all = std::getenv("WIIKIT_VKTRY") ? std::atoi(std::getenv("WIIKIT_VKTRY")) : 0;
const int vk_split = std::getenv("WIIKIT_VKSPLIT") ? std::atoi(std::getenv("WIIKIT_VKSPLIT")) : 150;
int vk_try = vk_try_all;
double ib_waited = 0;                              // of the time spent: waiting, not counted (2)
double chip_work = 0, chip_cost = 0;               // the chip's ms for a frame with its presents, and for an in-between
double chip_between = 0;                           // the same as chip_cost, but as the last ones drawn were
void vk_try_turn(double t) {
    static const char* alt = std::getenv("WIIKIT_VKALT");
    static double from = 0, every = 0;
    if (alt && every == 0 && (std::sscanf(alt, "%lf,%lf", &from, &every) != 2 || every <= 0)) every = 10;
    vk_try = alt && (t < from || (long)((t - from) / every) % 2) ? 0 : vk_try_all;
    vkgl_split(vk_try & 1 ? vk_split : 0);
    vkgl_apart(!(vk_try & 8)); vkgl_copies(vk_try & 16 ? 0 : 1); vk_whole = vk_try & 32; vk_lean = !(vk_try & 64); vkgl_idle_tests(vk_try & 128); vkgl_joining(!(vk_try & 256));
}
double ib_spent = 0;                               // ms of drawing and presenting since the last frame's end
double ib_work = 0, ib_cost = 0;                   // the usual, without the in-betweens; an in-between's
// A picture between makes the game's own thread slower, too (about 2 ms a frame in the city: they share the memory). Where
// that thread has hardly any time left, the game's speed comes first and the picture is left out. WIIKIT_IBGAME=MS; 0: never.
std::atomic<float> game_usual{0};                  // ms of its processor time a frame, lately (video_submit)
const float ib_game = std::getenv("WIIKIT_IBGAME") ? (float)std::atof(std::getenv("WIIKIT_IBGAME")) : 28.5f;
bool ib_behind() {
    if (ib_force) return false;
    if (g_vk && ib_game > 0 && game_usual > ib_game) return true;
    if (ib_work + ib_cost > 28.0) return true;
    if (g_vk && (vk_try & 4) && chip_work + chip_cost > 32.5) return true;
    std::lock_guard<std::mutex> lk(qmx);
    return q_frames >= 2;
}

// what of it was waiting for the chip
void ib_not_work() {
    if (!g_vk) return;
    const double w = vkgl_waited();
    if (vk_try & 2) { ib_spent -= w; ib_waited += w; }
}

// WIIKIT_RECORD_EACH=1: records not what each retrace shows but each picture
// once as it is finished, a frame without a halfway one twice: the video holds
// them all, however slow the PC.
const bool rec_each = std::getenv("WIIKIT_RECORD_EACH") && std::getenv("WIIKIT_RECORD_EACH")[0] == '1';
void record_frame(bool between);

// Android runs a thread that sleeps between its bursts at a low clock, and the
// bursts then take too long. This tells it how long the renderer's work for a
// frame may take and does (its performance hints, from Android 13 on): more
// speed when it is late, none when it is not. No setting is touched.
// The same for the game's own thread, which is what a slow frame waits for.
// WIIKIT_HINT=0: without; 1: the renderer's thread; 2: the game's; 4: the drawing commands' own (gx.cpp); 7 (as it is): all.
std::atomic<int> gp_tid{0};                        // gx.cpp's thread for the commands, if there is one
#ifdef __ANDROID__
template <int WHO> void hint_thread(double ms) {
    constexpr int64_t TARGET = WHO == 1 ? 20000000 : 22000000;         // both pictures of a frame, or the game's work for it, with room in its 33 ms
    static void* session = nullptr;
    static int (*report)(void*, int64_t) = nullptr;
    static int32_t of = 0;                         // the thread it is for: a quick load starts the game's anew
    const int32_t me = WHO == 1 ? (int32_t)gettid() : WHO == 2 ? (int32_t)g_game_tid.load() : (int32_t)gp_tid.load();
    if (me != of) {
        of = me;
        const char* e = std::getenv("WIIKIT_HINT");
        void* lib = !((e ? std::atoi(e) : 7) & WHO) ? nullptr : dlopen("libandroid.so", RTLD_NOW);
        if (lib) {
            auto manager = reinterpret_cast<void* (*)()>(dlsym(lib, "APerformanceHint_getManager"));
            auto create = reinterpret_cast<void* (*)(void*, const int32_t*, size_t, int64_t)>(dlsym(lib, "APerformanceHint_createSession"));
            report = reinterpret_cast<int (*)(void*, int64_t)>(dlsym(lib, "APerformanceHint_reportActualWorkDuration"));
            auto close = reinterpret_cast<void (*)(void*)>(dlsym(lib, "APerformanceHint_closeSession"));
            if (session && close) close(session);
            session = nullptr;
            void* m = manager && create && report ? manager() : nullptr;
            if (m) session = create(m, &me, 1, TARGET);
        }
        rt_log("video: performance hints for the %s thread: %s", WHO == 1 ? "renderer's" : WHO == 2 ? "game's" : "drawing commands'", session ? "yes" : "no");
    }
    if (session && ms > 0) report(session, (int64_t)(ms * 1e6));
}
#else
template <int WHO> void hint_thread(double) {}
#endif
void hint_work(double ms) { hint_thread<1>(ms); }

// the game's thread: its processor time a frame, in the last second (all, and the longest)
std::atomic<uint64_t> game_ns{0}, game_most{0}, game_n{0}, gp_ns{0}, gp_most{0}, gp_n{0};

// Play drawn smaller while it is too much for the chip (the user, 27 Dec: 960p in heavy moments like the Forest Beast, 1080p the
// rest; option heavy-960, WIIKIT_EASE=1). Down only where it helps: in-betweens were left out and the chip is full. Up again when
// both pictures would fit at full size; a try that failed makes the next one wait longer. Not in cutscenes without in-betweens:
// one picture a frame fits. WIIKIT_EASETEST=N: smaller and back every N frames (how a change looks, in a replay).
// How much there is to do shows only against the chip's clock, which falls with its load: 24 ms at 960p in the first boss's hall
// were as many at 1080p, and it stayed small (Duo, 27 Dec).
constexpr int EASE_Q = 8;                          // 960p
double chip_clock = 0;                             // of its highest, lately; 0: not known
void chip_clock_read() {
#ifdef __ANDROID__
    static double top = 0;
    static const int fd = [] {
        const std::string at = "/sys/class/kgsl/kgsl-3d0/";
        for (auto [now, most] : {std::pair{"gpuclk", "max_gpuclk"}, std::pair{"devfreq/cur_freq", "devfreq/max_freq"}})
            if (FILE* f = std::fopen((at + most).c_str(), "r")) {
                const bool ok = std::fscanf(f, "%lf", &top) == 1 && top > 0;
                std::fclose(f);
                if (int d = ok ? open((at + now).c_str(), O_RDONLY | O_CLOEXEC) : -1; d >= 0) return d;
            }
        return -1;
    }();
    static int n = 0;
    char s[32] = {};
    if (fd < 0 || n++ % 4 || pread(fd, s, sizeof s - 1, 0) <= 0) return;
    const double share = std::clamp(std::atof(s) / top, 0.05, 1.0);
    chip_clock = chip_clock > 0 ? chip_clock + (share - chip_clock) * 0.3 : share;
#endif
}
bool ease_on = std::getenv("WIIKIT_EASE") && std::getenv("WIIKIT_EASE")[0] == '1';
int eased(int full) {
    static const int test = std::getenv("WIIKIT_EASETEST") ? std::atoi(std::getenv("WIIKIT_EASETEST")) : 0;
    static bool low = false, tried = false;        // tried: up again by its own judgement
    static int since = 0, room = 0, calm = 0, wait = 1;                // game frames, 30 a second
    chip_clock_read();
    static uint32_t left_out = 0;                  // of the last 32 frames
    if (full > EASE_Q && test > 0) return frame_no / (uint64_t)test % 2 ? EASE_Q : full;
    if (full <= EASE_Q || !ease_on || !g_vk || !ib_on || (chunk_scene && !opt.inbetween_scenes)) {
        low = tried = false;
        since = room = calm = 0; wait = 1; left_out = 0;
        return full;
    }
    ++since;
    left_out = left_out << 1 | (ib_res.skip == ib::SKIP_BEHIND && !(ib_game > 0 && game_usual > ib_game));     // (not for the processor's sake)
    const double both = chip_work + chip_between;  // of 33.4 ms
    if (!low) {
        // (a clock not yet up comes up by itself, unless the chip is too warm: then it stays down, and more are left out)
        if (since < 30 || std::popcount(left_out) < (chip_clock > 0 && chip_clock < 0.8 ? 8 : 3) || both < 29) return full;
        wait = tried && since < 600 ? std::min(wait * 2, 16) : 1;
        rt_log("video: heavy: %.1f ms of the chip for a frame, its clock at %.0f %%, %d in-betweens left out: smaller", both, chip_clock * 100, std::popcount(left_out));
        low = true;
    } else {
        // at full clock; full size takes a fifth more (Forest Beast: 32.2 for 27.5). With no clock known it is tried when all is calm.
        room = chip_clock > 0 && both * chip_clock < 22.5 ? room + 1 : std::max(0, room - 4);
        calm = !(chip_clock > 0) && !left_out ? calm + 1 : 0;
        if (since < 90 * wait || (room < 90 && calm < 300 * wait)) return EASE_Q;
        rt_log("video: light again: %.1f ms of the chip for a frame, its clock at %.0f %%: full size", both, chip_clock * 100);
        low = false; tried = true;
    }
    since = room = calm = 0; left_out = 0;
    return low ? EASE_Q : full;
}

// The frame just drawn is complete (its XFB copy done): the picture between
// it and the last one, then the next frame's record starts.
void ib_frame_end() {
    if (g_vk) {
        double ms[3];
        vkgl_chip(ms);
        chip_work += (std::min(ms[0] + ms[2], 100.0) - chip_work) * 0.1;
        if (ms[1] > 0) chip_cost += (std::min(ms[1], 100.0) - chip_cost) * 0.1; else chip_cost *= 0.98;
        chip_between = ms[1] > 0 ? chip_between + (std::min(ms[1], 100.0) - chip_between) * 0.1 : std::min(chip_between, chip_work);
    }
    if (ib_on) {
        ++ibs.frames;
        ib_work += (std::clamp(ib_spent, 0.0, 100.0) - ib_work) * 0.1;
        const double own = ib_spent + ib_waited;
        ib_spent = ib_waited = 0;
        const bool apart = g_vk && (vk_try & 2);
        if (apart) { ib_waited = vkgl_waited(); ib_spent = -ib_waited; }       // of this chunk so far; its time is added below
        auto t0 = Clock::now();
        ib_res = ib::Result{};
        ib_now.scene = chunk_scene;
        if (!ib_old.whole || !ib_now.whole) ib_res.skip = ib::SKIP_FIRST;
        else if (ib_fast) ib_res.skip = ib::SKIP_FAST;
        else if (!opt.inbetween_scenes && (ib_now.scene || ib_old.scene)) ib_res.skip = ib::SKIP_SCENE;
        else if (ib_behind() || (ib_test_skip > 0 && frame_no % (uint64_t)ib_test_skip == 0)) ib_res.skip = ib::SKIP_BEHIND;
        else if (ib_now.bytes > VBO_QUARTER * 5 / 2) ib_res.skip = ib::SKIP_LATE;     // more than the ring still holds
        else {
            static const ib::Tuning tuning = [] { ib::Tuning t; const char* e = std::getenv("WIIKIT_IBRUNS"); t.run_on = !e || *e != '0'; return t; }();
            ib_res = ib::match(ib_now.f, ib_old.f, ib_jump, tuning);
            ib_jump = ib_res.jump;
        }
        auto t1 = Clock::now();
        if (ib_res.skip == ib::DRAWN) ib_draw_again();
        const double waited = apart ? vkgl_waited() : 0;
        auto t2 = Clock::now();
        ibs.match_ms += std::chrono::duration<double, std::milli>(t1 - t0).count();
        ibs.replay_ms += std::chrono::duration<double, std::milli>(t2 - t1).count();
        double cost = std::chrono::duration<double, std::milli>(t2 - t0).count();
        ib_spent -= cost;                              // counted with its chunk, below
        if (ib_res.skip == ib::DRAWN) ib_cost += (std::min(cost - waited, 100.0) - ib_cost) * 0.1;
        else if (ib_res.skip == ib::SKIP_BEHIND) ib_cost *= 0.98;    // tried again after a while
        hint_work(own + (ib_res.skip == ib::SKIP_BEHIND ? ib_cost : cost));
        ++ibs.skips[ib_res.skip];
        if (ib_res.skip == ib::DRAWN) {
            ibs.solid += ib_res.solid; ibs.exact += ib_res.exact; ibs.similar += ib_res.similar;
            ibs.camera += ib_res.moved_by_camera; ibs.left += ib_res.left;
            ibs.running += ib_res.running; ibs.running_in += ib_res.running > 0; ibs.leapt += ib_res.leapt;
            ibs.ortho += ib_res.ortho; ibs.ortho_matched += ib_res.ortho_matched;
            ibs.verts += ib_res.verts; ibs.verts_matched += ib_res.verts_matched;
            ibs.turn = std::max(ibs.turn, ib_res.turn);
            ibs.jump = std::max(ibs.jump, ib_res.jump);
        }
        static const bool tell = std::getenv("WIIKIT_IBLOG") != nullptr;
        if (tell) rt_log("between %llu: skip %d solid %d exact %d similar %d camera %d left %d ortho %d/%d verts %llu/%llu cam %d turn %.4f jump %.4f passes %zu",
                         (unsigned long long)frame_no, ib_res.skip, ib_res.solid, ib_res.exact, ib_res.similar, ib_res.moved_by_camera, ib_res.left,
                         ib_res.ortho_matched, ib_res.ortho, (unsigned long long)ib_res.verts_matched, (unsigned long long)ib_res.verts,
                         ib_res.have_camera, ib_res.turn, ib_res.jump, ib_now.f.to_texture.size());
        if (tell && ib_res.skip == ib::DRAWN && ib_reuse) rt_log("between %llu: passes left out %llX; so far %llu draws, %llu copies", (unsigned long long)frame_no, (unsigned long long)ib_skip, (unsigned long long)ib_left_out[0], (unsigned long long)ib_left_out[1]);
        // WIIKIT_IBDUMP=FIRST-LAST (of a replay, in-between numbers): what each draw's match does to it
        static int dump_lo = -1, dump_hi = -2;
        static const bool dump_on = std::getenv("WIIKIT_IBDUMP") && std::sscanf(std::getenv("WIIKIT_IBDUMP"), "%d-%d", &dump_lo, &dump_hi) == 2;
        if (dump_on && (int)frame_no >= dump_lo && (int)frame_no <= dump_hi && ib_res.skip == ib::DRAWN) {
            for (size_t i = 0; i < ib_now.f.copied.size(); ++i)
                rt_log("ibpass %llu pass %zu copied to %06X, a texture %d, refit %d", (unsigned long long)frame_no, i, ib_now.f.copied[i], (int)ib_now.f.to_texture[i], i < 64 ? (int)(ib_res.refit >> i & 1) : -1);
            for (size_t i = 0; i < ib_now.f.draws.size(); ++i) {
                const ib::Draw& d = ib_now.f.draws[i];
                if (d.pass == 0xFFFF) continue;
                const ib::Draw* o = d.match >= 0 ? &ib_old.f.draws[(size_t)d.match] : nullptr;
                float turn = 0, tex = 0, proj = 0;
                if (o) {
                    ib::each_bit(d.mats, [&](int m) {
                        const ib::Mat a = d.ortho || !ib_res.have_camera ? ib::matrix_of(ib_now.f, d, m) : ib::mul(ib_res.camera, ib::matrix_of(ib_now.f, d, m)), b = ib::matrix_of(ib_old.f, *o, m);
                        float off = 0, size = 1e-9f;
                        for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) { off = std::max(off, std::fabs(a.m[r][c] - b.m[r][c])); size = std::max(size, std::fabs(b.m[r][c])); }
                        turn = std::max(turn, off / size);
                    });
                    uint64_t seen = 0; int k = 0;
                    ib::each_bit(d.mats, [&](int m) { seen |= 7ull << m; });
                    ib::each_bit(d.rows, [&](int r) {
                        const float *a = &ib_now.f.pool[d.at + (size_t)k * 4], *b = &ib_old.f.pool[o->at + (size_t)k * 4];
                        ++k;
                        if (!(seen >> r & 1)) for (int c = 0; c < 4; ++c) tex = std::max(tex, std::fabs(a[c] - b[c]));
                    });
                    for (int c = 0; c < 6; ++c) proj = std::max(proj, std::fabs(d.proj[c] - o->proj[c]) / std::max(1e-9f, std::fabs(d.proj[c])));
                }
                ib::Mat q{};
                if (d.mats) q = ib::matrix_of(ib_now.f, d, __builtin_ctzll(d.mats));
                rt_log("ibdump %llu draw %zu match %d pass %u ortho %d verts %u mesh %08X shape %08X eye %.2f %.2f %.2f apart %.4f turn %.4f tex %.4f proj %.4f cam %d reads %llX bones %d mat %.3f %.3f %.3f %.2f %.3f %.3f %.3f %.2f %.3f %.3f %.3f %.2f size %.5f %.5f", (unsigned long long)frame_no, i, d.match, d.pass, d.ortho, d.verts,
                       (uint32_t)d.mesh, (uint32_t)d.shape, d.eye[0], d.eye[1], d.eye[2], o ? ib::apart(d.eye, o->eye) : -1.0f, turn, tex, proj, d.camera, (unsigned long long)d.reads, std::popcount(d.mats),
                       q.m[0][0], q.m[0][1], q.m[0][2], q.m[0][3], q.m[1][0], q.m[1][1], q.m[1][2], q.m[1][3], q.m[2][0], q.m[2][1], q.m[2][2], q.m[2][3], d.proj[0], d.proj[2]);
            }
        }
        std::swap(ib_now, ib_old);
    }
    ++frame_no;
    prompt_frame = frame_no;
    small_turn(false);
    if (below_at) below_turn(0);
    below_on = below_there;
    small_fx = g_vk ? small_fx_want : 0;
    if (int want = eased(scene_scale > 0 && chunk_scene ? scene_scale : play_scale); want != Q) {
        set_scale(want);                               // (what the pictures between are made of has no size: XF memory and the commands)
    }
    if (ib_on != ib_want) {
        xf_touch(0, 0x1058);
        xf_upload();
        ib_on = ib_want;
        for (int i = 0; i < XF_REGIONS; ++i) reg_lo[i] = reg_hi[i] = 0;
        ib_old = Recorded{};
        rt_log("video: in-between frames %s", ib_on ? "on" : "off");
    }
    if (ib_on) {
        ib_now.f.clear();
        {                                              // its buffers back to the game, pages and all
            std::lock_guard<std::mutex> lk(qmx);
            for (Span& sp : ib_now.spans)
                if (sp.buf.use_count() == 1 && spare.size() < 16) { sp.buf->clear(); spare.push_back(std::move(*sp.buf)); }
        }
        ib_now.spans.clear();
        ib_now.uploads.clear();
        ib_now.bytes = 0;
        ib_now.notes.clear();
        ib_now.times.clear();
        ib_now.scene_seen = false;
        ib_now.reach[0] = EFB_W; ib_now.reach[1] = EFB_H; ib_now.reach[2] = ib_now.reach[3] = 0;
        ib_reuse = g_vk ? ib_reuse_want : 0;
        ib_now.whole = true;
        state_save(ib_now.start);
    }
}

void exec(const Bytes& data) {
    const uint8_t *begin = data->data(), *end = begin + data->size();
    GpuScope gpu(0);
    run_from = begin;
    run_buf = &data;
    if (cap_f) cap_p = begin;
    run(begin, end);
    if (cap_f) cap_piece(end);
    if (ib_on && run_from < end) ib_now.spans.push_back({data, (size_t)(run_from - begin), data->size()});
}

void run(const uint8_t* p, const uint8_t* end) {
    ahead_end = end;
    while (p < end) {
        switch (*p++) {
        case VC_BP: ahead = p + 4; bp_set(rd<uint32_t>(p)); break;
        case VC_XF: {
            uint16_t a = rd<uint16_t>(p), n = rd<uint16_t>(p);
            if (g_vk && !std::memcmp(&xf[a], p, 4u * n)) { p += 4u * n; break; }
            std::memcpy(&xf[a], p, 4u * n);
            p += 4u * n;
            xf_touch(a, n);
            break;
        }
        case VC_DRAW: {
            ahead = p - 1;
            uint8_t prim = rd<uint8_t>(p), fl = rd<uint8_t>(p);
            const uint32_t pieces = rd<uint32_t>(p), block = rd<uint32_t>(p), at = rd<uint32_t>(p);
            const uint8_t* vtx = g_vtx[block].p + at;
            if (again && ib_pass < 64 && ib_skip >> ib_pass & 1) ++ib_left_out[0];
            else if (g_vk) draw_vk(prim, fl, p, pieces, g_vtx[block], at);
            else draw(prim, fl, p, pieces, vtx);
            if (again) ++ib_index;
            else if (ib_on) ib_capture(prim, fl, p, pieces, vtx);
            p += 4 * (size_t)pieces;
            break;
        }
        case VC_TEXUP: {
            uint8_t m = rd<uint8_t>(p);
            uint32_t id = rd<uint32_t>(p);
            int w = rd<uint16_t>(p), h = rd<uint16_t>(p), levels = rd<uint8_t>(p);
            Tex& t = texs[id];
            const bool packed = levels & TEX_PACKED;
            levels &= ~TEX_PACKED;
            // WIIKIT_TEXTINY=1: every texture 4 x 4 pixels of itself: what reading them costs at the very most (wrong pictures)
            static const bool tiny = std::getenv("WIIKIT_TEXTINY") && std::getenv("WIIKIT_TEXTINY")[0] == '1';
            if (tiny) { w = std::min(w, 4); h = std::min(h, 4); levels = 1; }
            ensure_tex(t, w, h, levels, packed);
            if (cap_f && !again) cap_known.insert(id);
            if (ib_on && !again) ++ib_now.uploads[id];
            if (hdtex_on() && !again && !replaying) hd_upload(id, t);
            const bool skip = again && ib_now.uploads[id] < 2;      // the second time it is there already
            const VtxBlock& from = g_vtx[rd<uint32_t>(p)];
            size_t at = rd<uint32_t>(p);
            for (int l = 0; l < levels && !skip; ++l) {
                int lw = std::max(1, w >> l), lh = std::max(1, h >> l);
                if (g_vk) vkgl_level(t.name, l, lw, lh, from.buffer, at);
                else glTextureSubImage2D(t.name, l, 0, 0, lw, lh, GL_RGBA, GL_UNSIGNED_BYTE, from.p + at);
                at += packed ? gxtex_bc1_size(lw, lh) : (size_t)lw * lh * 4;
            }
            map_src[m] = id;
            vk_tex = true;
            break;
        }
        case VC_TEXBIND: {
            uint8_t m = rd<uint8_t>(p);
            map_src[m] = rd<uint32_t>(p);
            vk_tex = true;
            if (cap_f && !again) cap_texture((uint32_t)map_src[m]);
            break;
        }
        case VC_TEXDROP: {                             // not bound for long: no draw of this frame or the last has it
            uint32_t id = rd<uint32_t>(p);
            if (again) break;
            auto it = texs.find(id);
            if (it == texs.end()) break;
            if (it->second.name) glDeleteTextures(1, &it->second.name);
            hd_drop(it->second);
            texs.erase(it);
            break;
        }
        case VC_TEXEFB: { uint8_t m = rd<uint8_t>(p); map_src[m] = 1ull << 32 | rd<uint32_t>(p); vk_tex = true; break; }
        case VC_FRAME:
            if (again) break;
            if (ib_on) ib_now.spans.push_back({*run_buf, (size_t)(run_from - (*run_buf)->data()), (size_t)(p - (*run_buf)->data())});
            run_from = p;
            ib_frame_end();
            if (hdtex_on()) hd_frame();
            if (g_vk) vkgl_submit(0);
            if (rec_each) record_frame(ib_on && ib_res.skip == ib::DRAWN);
            if (replaying) {
                ++replay_n;
                if (ib_on && ib_res.skip == ib::DRAWN) replay_picture(mids[last_xfb].t, "-between");
                replay_picture(xfbs[last_xfb], "");
            } else cap_frame(p);
            break;
        case VC_DRAWDONE: if (!again && !replaying) gx_draw_done_reached(); break;
        default: rt_die("video: bad record byte %02X", p[-1]);
        }
    }
}

// ---- presenting -----------------------------------------------------------------------------------
uint32_t crc_table[256];
uint32_t crc32(const uint8_t* p, size_t n, uint32_t c = 0xFFFFFFFFu) {
    if (!crc_table[1])
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t k = i;
            for (int j = 0; j < 8; ++j) k = k & 1 ? 0xEDB88320u ^ (k >> 1) : k >> 1;
            crc_table[i] = k;
        }
    for (size_t i = 0; i < n; ++i) c = crc_table[(c ^ p[i]) & 255] ^ (c >> 8);
    return c;
}

}  // namespace

// a PNG with stored (uncompressed) deflate blocks
void write_png(const std::string& path, int w, int h, const uint8_t* rgba) {
    std::vector<uint8_t> raw;
    for (int y = 0; y < h; ++y) {
        raw.push_back(0);
        raw.insert(raw.end(), rgba + (size_t)y * w * 4, rgba + (size_t)(y + 1) * w * 4);
    }
    std::vector<uint8_t> z = {0x78, 0x01};
    uint32_t a = 1, b = 0;
    for (uint8_t c : raw) { a = (a + c) % 65521; b = (b + a) % 65521; }
    for (size_t off = 0; off < raw.size() || off == 0;) {
        size_t n = std::min<size_t>(65535, raw.size() - off);
        z.push_back(off + n == raw.size() ? 1 : 0);
        z.push_back((uint8_t)n); z.push_back((uint8_t)(n >> 8));
        z.push_back((uint8_t)~n); z.push_back((uint8_t)(~n >> 8));
        z.insert(z.end(), raw.begin() + (ptrdiff_t)off, raw.begin() + (ptrdiff_t)(off + n));
        off += n;
        if (off == raw.size()) break;
    }
    uint32_t ad = b << 16 | a;
    for (int i = 3; i >= 0; --i) z.push_back((uint8_t)(ad >> (8 * i)));
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return;
    auto be = [&](uint32_t v) { uint8_t t[4] = {(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v};
                                std::fwrite(t, 1, 4, f); };
    auto chunk = [&](const char* type, const std::vector<uint8_t>& d) {
        be((uint32_t)d.size());
        std::vector<uint8_t> td(type, type + 4);
        td.insert(td.end(), d.begin(), d.end());
        std::fwrite(td.data(), 1, td.size(), f);
        be(crc32(td.data(), td.size()) ^ 0xFFFFFFFFu);
    };
    std::fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    std::vector<uint8_t> ihdr = {(uint8_t)(w >> 24), (uint8_t)(w >> 16), (uint8_t)(w >> 8), (uint8_t)w,
                                 (uint8_t)(h >> 24), (uint8_t)(h >> 16), (uint8_t)(h >> 8), (uint8_t)h,
                                 8, 6, 0, 0, 0};
    chunk("IHDR", ihdr);
    chunk("IDAT", z);
    chunk("IEND", {});
    std::fclose(f);
}

namespace {

// Where the picture sits in a window of w x h (pixels or window units): the
// TV's screen, 4:3 or 16:9 as SYSCONF says, as large as the window allows and
// centred; of its 480 lines (NTSC) VI scans the XFB out over its active ones,
// centred too (360 for a game letterboxing 16:9 on a 4:3 screen).
float screen_aspect() { const float w = video_wide(); return w > 0 ? w : opt.widescreen ? 16.0f / 9 : 4.0f / 3; }
struct Rect { float x, y, w, h; };
Rect picture_rect(float w, float h) {
    float aspect = screen_aspect();
    float sw = w, sh = w / aspect;
    if (sh > h) { sh = h; sw = h * aspect; }
    float ph = sh * (float)std::min<uint32_t>(vi_lines.load(), 480) / 480;
    return {(w - sw) / 2, (h - ph) / 2, sw, ph};
}

// The Wii Remote on the mouse and the keyboard. The mouse over the picture
// is the pointer; the buttons come from a key file (--keys, keys.txt next to
// the extracted disc by default), written with the defaults when there is
// none. Home has no key: Esc opens the port's own menu (video_run) instead
// of the Wii's; F11 and Alt+Enter switch fullscreen. The file's
// [Classic Controller] section does the same for the Classic Controller
// (video_classic); a file without one takes the defaults' for it.
// a key or a mouse button (mask); drag: only while the mouse moves fast with the button held;
// classic: bits are the Classic's (KPAD's bits, and the sticks' directions from kStick)
struct Binding { SDL_Scancode key; uint32_t mouse; uint32_t bits; bool shake; bool drag; bool classic; };
// not Remote buttons: the Remote raised, pointing up (PadState::tilt)
constexpr uint32_t kRaisePlus = 1u << 24, kRaiseMinus = 1u << 25;
constexpr uint32_t kWalk = 1u << 26;                // the Nunchuk's stick at half its travel
// the Classic's buttons (KPAD_CL_*), and its sticks pushed to the full by a key
enum : uint32_t { CL_UP = 0x0001, CL_LEFT = 0x0002, CL_ZR = 0x0004, CL_X = 0x0008, CL_A = 0x0010,
                  CL_Y = 0x0020, CL_B = 0x0040, CL_ZL = 0x0080, CL_R = 0x0200, CL_PLUS = 0x0400,
                  CL_HOME = 0x0800, CL_MINUS = 0x1000, CL_L = 0x2000, CL_DOWN = 0x4000, CL_RIGHT = 0x8000 };
constexpr uint32_t kStick = 1u << 16;               // L up, down, left, right, then R's: kStick << 0..7
std::vector<Binding> bindings;
int keys_input = INPUT_MODE_AUTO;                        // the key file's Input
bool face_by_label = false;                         // the key file's Face Buttons = Label
float dead_zone = 0.15f;                            // the key file's Dead Zone: of the sticks' travel, radial

const char* DEFAULT_KEYS =
    "# wiiboot's keys: each Wii Remote button, then the keys and mouse buttons that press it.\n"
    "# Keys by SDL's names (https://wiki.libsdl.org/SDL3/SDL_Scancode): A..Z, 0..9, Return,\n"
    "# Space, Tab, Backspace, Left Shift, Up, Down, Left, Right, Keypad Enter, F1..F10...\n"
    "# Mouse buttons: Mouse Left, Mouse Right, Mouse Middle, Mouse X1, Mouse X2; Drag Left, Drag Right,\n"
    "# Drag Middle: the button held and the mouse moving fast (a swing: Shake = Drag Left).\n"
    "# Fixed: Esc (the pause box), F11 and Alt+Enter (fullscreen), F12 (trace a frame's GX commands). Delete the file for the defaults.\n"
    "A     = Return, Keypad Enter, Mouse Left\n"
    "B     = Backspace, Mouse Right\n"
    "Up    = W, Up\n"
    "Down  = S, Down\n"
    "Left  = A, Left\n"
    "Right = D, Right\n"
    "Plus  = Tab\n"
    "Minus = Q\n"
    "1     = 1\n"
    "2     = 2\n"
    "Shake = Space, Mouse Middle\n"
    "\n"
    "[Classic Controller]\n"
    "# For a game that plays with the Classic Controller: its buttons and sticks on keys and mouse buttons.\n"
    "# A gamepad is a Classic Controller too, on the channels in the order the pads are plugged in. Channel 1\n"
    "# takes the keys, the mouse and the first pad at once (Input = Pad or Keyboard: only one of them;\n"
    "# wiiboot --input says the same).\n"
    "# The pad: its triggers are ZL and ZR, its shoulders L and R, Start +, Back -, its guide button Home.\n"
    "# Face Buttons = Position: the right one is A, the bottom one B, the top one X, the left one Y (the\n"
    "# Classic's own layout); Label: the button labelled A (Cross) is A, B (Circle) B, X (Square) X, Y (Triangle) Y.\n"
    "# Dead Zone: how far the pad's sticks move before they count, of their travel.\n"
    "Input        = Auto\n"
    "Face Buttons = Position\n"
    "Dead Zone    = 0.15\n"
    "A     = Return, Space\n"
    "B     = Backspace, C\n"
    "X     = R\n"
    "Y     = F\n"
    "L     = Left Shift\n"
    "R     = E\n"
    "ZL    = Mouse Right\n"
    "ZR    = Mouse Left\n"
    "Plus  = Tab\n"
    "Minus = Q\n"
    "Home  = H\n"
    "Up    = Up\n"
    "Down  = Down\n"
    "Left  = Left\n"
    "Right = Right\n"
    "Left Stick Up    = W\n"
    "Left Stick Down  = S\n"
    "Left Stick Left  = A\n"
    "Left Stick Right = D\n"
    "Right Stick Up    =\n"
    "Right Stick Down  =\n"
    "Right Stick Left  =\n"
    "Right Stick Right =\n";

std::string trim(const std::string& t) {
    size_t a = t.find_first_not_of(" \t\r"), b = t.find_last_not_of(" \t\r");
    return a == std::string::npos ? std::string() : t.substr(a, b - a + 1);
}

// The bindings of a key file's text: the Remote's lines (before any section,
// or under [Wii Remote]) if remote, the [Classic Controller] section's if
// classic. True if the text has a Classic section.
bool parse_keys(const std::string& text, const std::string& path, bool remote, bool classic) {
    struct Btn { const char* name; uint32_t bits; };
    static const Btn buttons[] = {{"A", 0x0800}, {"B", 0x0400}, {"Up", 0x0008}, {"Down", 0x0004},
                                  {"Left", 0x0001}, {"Right", 0x0002}, {"Plus", 0x0010}, {"Minus", 0x1000},
                                  {"1", 0x0200}, {"2", 0x0100}, {"Shake", 0},
                                  {"Raise", kRaisePlus}, {"Raise Alt", kRaiseMinus},
                                  {"C", 0x4000}, {"Z", 0x2000},                  // the Nunchuk's
                                  {"Stick Up", kStick << 0}, {"Stick Down", kStick << 1},
                                  {"Stick Left", kStick << 2}, {"Stick Right", kStick << 3}, {"Walk", kWalk}};
    static const Btn cl_buttons[] = {{"A", CL_A}, {"B", CL_B}, {"X", CL_X}, {"Y", CL_Y}, {"L", CL_L}, {"R", CL_R},
                                     {"ZL", CL_ZL}, {"ZR", CL_ZR}, {"Plus", CL_PLUS}, {"Minus", CL_MINUS},
                                     {"Home", CL_HOME}, {"Up", CL_UP}, {"Down", CL_DOWN}, {"Left", CL_LEFT},
                                     {"Right", CL_RIGHT},
                                     {"Left Stick Up", kStick << 0}, {"Left Stick Down", kStick << 1},
                                     {"Left Stick Left", kStick << 2}, {"Left Stick Right", kStick << 3},
                                     {"Right Stick Up", kStick << 4}, {"Right Stick Down", kStick << 5},
                                     {"Right Stick Left", kStick << 6}, {"Right Stick Right", kStick << 7}};
    static const Btn mice[] = {{"Mouse Left", SDL_BUTTON_LMASK}, {"Mouse Right", SDL_BUTTON_RMASK},
                               {"Mouse Middle", SDL_BUTTON_MMASK}, {"Mouse X1", SDL_BUTTON_X1MASK},
                               {"Mouse X2", SDL_BUTTON_X2MASK}};
    bool in_classic = false, has_classic = false;
    size_t start = 0;
    for (int line = 1; start < text.size(); ++line) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        std::string l = trim(text.substr(start, end - start));
        start = end + 1;
        if (l.empty() || l[0] == '#') continue;
        if (l[0] == '[') {
            std::string sec = trim(l.substr(1, l.find(']') - 1));
            in_classic = SDL_strcasecmp(sec.c_str(), "Classic Controller") == 0 || SDL_strcasecmp(sec.c_str(), "Classic") == 0;
            has_classic |= in_classic;
            if (!in_classic && SDL_strcasecmp(sec.c_str(), "Wii Remote") != 0 && SDL_strcasecmp(sec.c_str(), "Remote") != 0)
                rt_log("video: %s:%d: no section [%s] ([Wii Remote], [Classic Controller])", path.c_str(), line, sec.c_str());
            continue;
        }
        if (in_classic ? !classic : !remote) continue;
        size_t eq = l.find('=');
        std::string lhs = eq == std::string::npos ? l : trim(l.substr(0, eq));
        std::string rest = eq == std::string::npos ? std::string() : trim(l.substr(eq + 1));
        if (in_classic && eq != std::string::npos) {                   // the section's settings
            if (SDL_strcasecmp(lhs.c_str(), "Input") == 0) {
                static const char* names[] = {"Auto", "Pad", "Keyboard"};
                int v = -1;
                for (int i = 0; i < 3; ++i)
                    if (SDL_strcasecmp(rest.c_str(), names[i]) == 0) v = i;
                if (v < 0) rt_log("video: %s:%d: Input is Auto, Pad or Keyboard", path.c_str(), line);
                else keys_input = v;
                continue;
            }
            if (SDL_strcasecmp(lhs.c_str(), "Face Buttons") == 0) {
                if (SDL_strcasecmp(rest.c_str(), "Label") == 0) face_by_label = true;
                else if (SDL_strcasecmp(rest.c_str(), "Position") == 0) face_by_label = false;
                else rt_log("video: %s:%d: Face Buttons is Position or Label", path.c_str(), line);
                continue;
            }
            if (SDL_strcasecmp(lhs.c_str(), "Dead Zone") == 0) {
                dead_zone = std::clamp((float)std::atof(rest.c_str()), 0.0f, 0.9f);
                continue;
            }
        }
        const Btn* b = nullptr;
        if (eq != std::string::npos) {
            if (in_classic) {
                for (const Btn& c : cl_buttons)
                    if (SDL_strcasecmp(lhs.c_str(), c.name) == 0) b = &c;
            } else {
                for (const Btn& c : buttons)
                    if (SDL_strcasecmp(lhs.c_str(), c.name) == 0) b = &c;
            }
        }
        if (!b) {
            if (in_classic) rt_log("video: %s:%d: not a Classic Controller button (A B X Y L R ZL ZR Plus Minus Home Up Down Left Right, "
                                   "Left Stick Up..., Right Stick Up...) or setting (Input, Face Buttons, Dead Zone)", path.c_str(), line);
            else rt_log("video: %s:%d: not a Remote button (A B Up Down Left Right Plus Minus 1 2 Shake Raise; the Nunchuk's "
                        "C Z Stick Up/Down/Left/Right Walk)", path.c_str(), line);
            continue;
        }
        for (size_t p = 0; p <= rest.size();) {
            size_t q = rest.find(',', p);
            if (q == std::string::npos) q = rest.size();
            std::string name = trim(rest.substr(p, q - p));
            p = q + 1;
            if (name.empty()) continue;
            Binding k{SDL_SCANCODE_UNKNOWN, 0, b->bits, !in_classic && b->bits == 0, false, in_classic};
            for (const Btn& m : mice)
                if (SDL_strcasecmp(name.c_str(), m.name) == 0) k.mouse = m.bits;
            static const Btn drags[] = {{"Drag Left", SDL_BUTTON_LMASK}, {"Drag Right", SDL_BUTTON_RMASK},
                                        {"Drag Middle", SDL_BUTTON_MMASK}};
            for (const Btn& m : drags)
                if (SDL_strcasecmp(name.c_str(), m.name) == 0) { k.mouse = m.bits; k.drag = true; }
            if (!k.mouse) k.key = SDL_GetScancodeFromName(name.c_str());
            if (!k.mouse && k.key == SDL_SCANCODE_UNKNOWN) { rt_log("video: %s:%d: no key named \"%s\"", path.c_str(), line, name.c_str()); continue; }
            bindings.push_back(k);
        }
    }
    return has_classic;
}

void load_keys(const std::string& path) {
    std::string text;
    if (FILE* f = std::fopen(path.c_str(), "rb")) {
        char buf[4096];
        for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) text.append(buf, n);
        std::fclose(f);
    } else {
        text = DEFAULT_KEYS;
        if (FILE* out = std::fopen(path.c_str(), "wb")) {
            std::fputs(DEFAULT_KEYS, out);
            std::fclose(out);
            rt_log("video: wrote the default keys to %s", path.c_str());
        }
    }
    bindings.clear();
    if (!parse_keys(text, path, true, true)) parse_keys(DEFAULT_KEYS, "(the default keys)", false, true);
}

// ---- gamepads, as Classic Controllers ----------------------------------------------------------
// A pad keeps its channel while it stays plugged in; a new one takes the
// lowest free channel (from channel 2 with Input = Keyboard, channel 1 being
// the keyboard's alone).
SDL_Gamepad* chan_pad[4] = {};
std::atomic<bool> rumble_want[4];
int input_mode() { return opt.input >= 0 ? opt.input : keys_input; }

void pad_added(SDL_JoystickID id) {
    for (SDL_Gamepad* g : chan_pad)
        if (g && SDL_GetGamepadID(g) == id) return;
    int first = input_mode() == INPUT_MODE_KEYBOARD ? 1 : 0, chan = -1;
    for (int i = first; i < 4 && chan < 0; ++i)
        if (!chan_pad[i]) chan = i;
    if (chan < 0) { rt_log("video: a fifth pad (%s): no channel for it", SDL_GetGamepadNameForID(id)); return; }
    SDL_Gamepad* g = SDL_OpenGamepad(id);
    if (!g) { rt_log("video: pad %s: %s", SDL_GetGamepadNameForID(id), SDL_GetError()); return; }
    chan_pad[chan] = g;
    rt_log("video: pad \"%s\" (%s) on channel %d%s", SDL_GetGamepadName(g),
           SDL_GetGamepadStringForType(SDL_GetGamepadType(g)), chan + 1,
           chan == 0 && input_mode() == INPUT_MODE_AUTO ? ", with the keyboard and the mouse" : "");
}

void pad_removed(SDL_JoystickID id) {
    for (int i = 0; i < 4; ++i)
        if (chan_pad[i] && SDL_GetGamepadID(chan_pad[i]) == id) {
            rt_log("video: pad \"%s\" off channel %d", SDL_GetGamepadName(chan_pad[i]), i + 1);
            SDL_CloseGamepad(chan_pad[i]);
            chan_pad[i] = nullptr;
        }
}

float axis(SDL_Gamepad* g, SDL_GamepadAxis a) { return std::clamp(SDL_GetGamepadAxis(g, a) / 32767.0f, -1.0f, 1.0f); }

// a stick through the dead zone (radial, the rest of the travel rescaled to
// 0..1), y up
void stick(SDL_Gamepad* g, SDL_GamepadAxis ax, SDL_GamepadAxis ay, float& x, float& y) {
    x = axis(g, ax);
    y = -axis(g, ay);
    float m = std::hypot(x, y);
    float k = m <= dead_zone ? 0.0f : std::min(1.0f, (m - dead_zone) / (1 - dead_zone)) / m;
    x *= k;
    y *= k;
}

// Android: the face buttons by their places, not by what is printed on them (video_option "face-buttons")
bool face_by_place = [] { const char* e = std::getenv("WIIKIT_FACE"); return e && !std::strcmp(e, "position"); }();

// A port's own table of the pad's buttons (video_option "buttons"): "a=a b=b ... zl=l2 report=l3+r3".
// On the left what it does: the Classic's buttons, or a name of the port's (video_set_actions), told once a
// press; on the right one button of the pad or several held together. The pad's are named as Android has
// them, a being the one printed A. Buttons of a combination held together do nothing else until let go.
struct PadUse { uint32_t need, bits; std::string action; bool on = false; };
std::vector<PadUse> pad_map;
uint32_t pad_eaten = 0;                                // buttons of a combination, until let go
void (*pad_action)(const std::string& name) = nullptr;
constexpr struct { const char* name; int button; } PAD_NAMES[] = {
    {"a", SDL_GAMEPAD_BUTTON_SOUTH}, {"b", SDL_GAMEPAD_BUTTON_EAST}, {"x", SDL_GAMEPAD_BUTTON_WEST}, {"y", SDL_GAMEPAD_BUTTON_NORTH},
    {"l1", SDL_GAMEPAD_BUTTON_LEFT_SHOULDER}, {"r1", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER}, {"l2", 30}, {"r2", 31},
    {"l3", SDL_GAMEPAD_BUTTON_LEFT_STICK}, {"r3", SDL_GAMEPAD_BUTTON_RIGHT_STICK}, {"start", SDL_GAMEPAD_BUTTON_START}, {"select", SDL_GAMEPAD_BUTTON_BACK},
    {"home", SDL_GAMEPAD_BUTTON_GUIDE}, {"up", SDL_GAMEPAD_BUTTON_DPAD_UP}, {"down", SDL_GAMEPAD_BUTTON_DPAD_DOWN},
    {"left", SDL_GAMEPAD_BUTTON_DPAD_LEFT}, {"right", SDL_GAMEPAD_BUTTON_DPAD_RIGHT}};
constexpr struct { const char* name; uint32_t bit; } GAME_NAMES[] = {
    {"a", CL_A}, {"b", CL_B}, {"x", CL_X}, {"y", CL_Y}, {"l", CL_L}, {"r", CL_R}, {"zl", CL_ZL}, {"zr", CL_ZR}, {"plus", CL_PLUS}, {"minus", CL_MINUS},
    {"home", CL_HOME}, {"up", CL_UP}, {"down", CL_DOWN}, {"left", CL_LEFT}, {"right", CL_RIGHT}};
bool set_pad_map(const std::string& text) {
    std::vector<PadUse> m;
    for (size_t i = 0; i < text.size();) {
        size_t e = std::min(text.find(' ', i), text.size()), q = text.find('=', i);
        if (q == std::string::npos || q >= e) { if (e > i) return false; i = e + 1; continue; }
        PadUse u{0, 0, text.substr(i, q - i)};
        for (size_t p = q + 1; p < e;) {
            size_t n = std::min(text.find('+', p), e);
            const std::string b = text.substr(p, n - p);
            bool found = false;
            for (auto& k : PAD_NAMES) if (b == k.name) { u.need |= 1u << k.button; found = true; }
            if (!found) return false;
            p = n + 1;
        }
        for (auto& k : GAME_NAMES) if (u.action == k.name) u.bits = k.bit;
        if (u.need) m.push_back(u);
        i = e + 1;
    }
    std::stable_sort(m.begin(), m.end(), [](auto& a, auto& b) { return std::popcount(a.need) > std::popcount(b.need); });   // combinations first
    pad_map = std::move(m);
    pad_eaten = 0;
    return true;
}
uint32_t mapped(SDL_Gamepad* g) {
    uint32_t down = 0;
    for (auto& k : PAD_NAMES) {
        int b = k.button;
        if (b >= 30 ? axis(g, b == 30 ? SDL_GAMEPAD_AXIS_LEFT_TRIGGER : SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 0.5f : SDL_GetGamepadButton(g, (SDL_GamepadButton)b)) {
            // Xbox style: A and B, X and Y change places
            if (face_by_place) b = b == SDL_GAMEPAD_BUTTON_SOUTH ? SDL_GAMEPAD_BUTTON_EAST : b == SDL_GAMEPAD_BUTTON_EAST ? SDL_GAMEPAD_BUTTON_SOUTH
                                 : b == SDL_GAMEPAD_BUTTON_WEST ? SDL_GAMEPAD_BUTTON_NORTH : b == SDL_GAMEPAD_BUTTON_NORTH ? SDL_GAMEPAD_BUTTON_WEST : b;
            down |= 1u << b;
        }
    }
    pad_eaten &= down;
    uint32_t bits = 0;
    for (PadUse& u : pad_map) {
        const bool several = std::popcount(u.need) > 1;
        const bool on = (down & u.need) == u.need && (several || !(pad_eaten & u.need));
        if (on && several) pad_eaten |= u.need;
        if (on) bits |= u.bits;
        if (on && !u.on && !u.bits && pad_action) pad_action(u.action);
        u.on = on;
    }
    return bits;
}

ClassicState classic_from_pad(SDL_Gamepad* g) {
    ClassicState s;
    s.connected = true;
    if (pad_map.size()) {
        s.buttons = mapped(g);
    } else {
    static const struct { SDL_GamepadButton b; uint32_t bit; } fixed[] = {
        {SDL_GAMEPAD_BUTTON_DPAD_UP, CL_UP}, {SDL_GAMEPAD_BUTTON_DPAD_DOWN, CL_DOWN},
        {SDL_GAMEPAD_BUTTON_DPAD_LEFT, CL_LEFT}, {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, CL_RIGHT},
        {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, CL_L}, {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, CL_R},
        {SDL_GAMEPAD_BUTTON_START, CL_PLUS}, {SDL_GAMEPAD_BUTTON_BACK, CL_MINUS}, {SDL_GAMEPAD_BUTTON_GUIDE, CL_HOME}};
    for (auto& f : fixed)
        if (SDL_GetGamepadButton(g, f.b)) s.buttons |= f.bit;
    // the face buttons: by position, the Classic's own layout (A right, B
    // bottom, X top, Y left), or by the pad's labels
    static const struct { SDL_GamepadButton b; uint32_t pos; } face[] = {
        {SDL_GAMEPAD_BUTTON_EAST, CL_A}, {SDL_GAMEPAD_BUTTON_SOUTH, CL_B},
        {SDL_GAMEPAD_BUTTON_NORTH, CL_X}, {SDL_GAMEPAD_BUTTON_WEST, CL_Y}};
    for (auto& f : face) {
        if (!SDL_GetGamepadButton(g, f.b)) continue;
        uint32_t bit = f.pos;
#ifdef __ANDROID__
        // Android names a pad's buttons by what is printed on them, and SDL takes
        // its A for the bottom one, wherever it is: A is A, unless WIIKIT_FACE=position
        if (!face_by_place) bit = f.pos == CL_B ? CL_A : f.pos == CL_A ? CL_B : f.pos == CL_Y ? CL_X : CL_Y;
        else
#endif
        if (face_by_label) switch (SDL_GetGamepadButtonLabel(g, f.b)) {
            case SDL_GAMEPAD_BUTTON_LABEL_A: case SDL_GAMEPAD_BUTTON_LABEL_CROSS: bit = CL_A; break;
            case SDL_GAMEPAD_BUTTON_LABEL_B: case SDL_GAMEPAD_BUTTON_LABEL_CIRCLE: bit = CL_B; break;
            case SDL_GAMEPAD_BUTTON_LABEL_X: case SDL_GAMEPAD_BUTTON_LABEL_SQUARE: bit = CL_X; break;
            case SDL_GAMEPAD_BUTTON_LABEL_Y: case SDL_GAMEPAD_BUTTON_LABEL_TRIANGLE: bit = CL_Y; break;
            default: break;
        }
        s.buttons |= bit;
    }
    }
    // the triggers are ZL and ZR (the Classic Controller Pro's place for
    // them); L and R, digital on the Pro, report their analog value full
    if (pad_map.empty()) {
        if (axis(g, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 0.5f) s.buttons |= CL_ZL;
        if (axis(g, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 0.5f) s.buttons |= CL_ZR;
    }
    s.lt = s.buttons & CL_L ? 1.0f : 0.0f;
    s.rt = s.buttons & CL_R ? 1.0f : 0.0f;
    stick(g, SDL_GAMEPAD_AXIS_LEFTX, SDL_GAMEPAD_AXIS_LEFTY, s.lx, s.ly);
    stick(g, SDL_GAMEPAD_AXIS_RIGHTX, SDL_GAMEPAD_AXIS_RIGHTY, s.rx, s.ry);
    return s;
}

// channel 1's two sources as one: buttons OR'd, each stick the one deflected
// more (never summed: WASD and the stick together are no faster)
void merge(ClassicState& a, const ClassicState& b) {
    a.connected |= b.connected;
    a.buttons |= b.buttons;
    if (std::hypot(b.lx, b.ly) > std::hypot(a.lx, a.ly)) { a.lx = b.lx; a.ly = b.ly; }
    if (std::hypot(b.rx, b.ry) > std::hypot(a.rx, a.ry)) { a.rx = b.rx; a.ry = b.ry; }
    a.lt = std::max(a.lt, b.lt);
    a.rt = std::max(a.rt, b.rt);
}

// a controller drawn on a touch screen by the port (video_touch): one more source of channel 1
std::mutex touch_mx;
ClassicState touch_now;
Taps touch_taps;                                       // its buttons, for the game's own looks (video_classic_look)

// the Remote's motor on the channel's pad: on and off as the game asks,
// renewed while it stays on (SDL's rumble lasts as long as it is told)
void update_rumble() {
    static bool on[4];
    static Clock::time_point renewed[4];
    auto now = Clock::now();
    for (int i = 0; i < 4; ++i) {
        bool want = rumble_want[i].load() && chan_pad[i];
        if (want && (!on[i] || now - renewed[i] > std::chrono::milliseconds(500))) {
            SDL_RumbleGamepad(chan_pad[i], 0x6000, 0xA000, 1000);
            renewed[i] = now;
        } else if (!want && on[i] && chan_pad[i]) {
            SDL_RumbleGamepad(chan_pad[i], 0, 0, 0);
        }
        on[i] = want;
    }
}
// A test's script: the setting's own words, or with @FILE that file's (Windows holds 32,000 letters in a setting, hours need more)
const char* script_text(const char* name) {
    const char* e = std::getenv(name);
    if (!e || *e != '@') return e;
    auto* text = new std::string;                      // (kept as long as the program runs)
    if (FILE* f = std::fopen(e + 1, "rb")) {
        char b[4096];
        for (size_t n; (n = std::fread(b, 1, sizeof b, f)) > 0;) text->append(b, n);
        std::fclose(f);
    } else rt_log("no script %s", e + 1);
    return text->c_str();
}

void update_pad() {
    const bool* ks = SDL_GetKeyboardState(nullptr);
    PadState p;
    bool alt = SDL_GetModState() & SDL_KMOD_ALT;           // Alt+Enter is fullscreen, nothing else
    float mx = 0, my = 0;
    SDL_MouseButtonFlags mb = SDL_GetMouseState(&mx, &my);
    // the mouse's speed, in window heights a second over the last 40 ms or so;
    // a drag counts from kDragSpeed, and lasts kDragHold after it slows
    // down, so that a quick flick still gives the game a few samples
    constexpr float kDragSpeed = 1.5f;
    constexpr double kDragHold = 0.12;
    static float lx = mx, ly = my, speed = 0;
    static Clock::time_point lt = Clock::now(), drag_until{};
    {
        auto now = Clock::now();
        double dt = std::chrono::duration<double>(now - lt).count();
        int ww0 = 0, wh0 = 0;
        SDL_GetWindowSize(win, &ww0, &wh0);
        if (dt > 0.002 && wh0 > 0) {
            float v = std::hypot(mx - lx, my - ly) / (float)wh0 / (float)dt;
            float a = (float)std::min(1.0, dt / 0.04);
            speed += (v - speed) * a;
            lx = mx; ly = my; lt = now;
            if (speed > kDragSpeed)
                drag_until = now + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(kDragHold));
        }
    }
    bool dragging = Clock::now() < drag_until;
    uint32_t cl = 0;                                          // the Classic's buttons and stick directions from keys
    for (const Binding& k : bindings) {
        bool down = k.mouse ? (mb & k.mouse) != 0 && (!k.drag || dragging)
                            : ks[k.key] && !(alt && (k.key == SDL_SCANCODE_RETURN || k.key == SDL_SCANCODE_KP_ENTER));
        if (!down) continue;
        if (k.classic) { cl |= k.bits; continue; }
        p.buttons |= k.bits;
        if (k.shake) p.shake = true;
        if (k.bits & kRaisePlus) p.tilt = 1;
        if (k.bits & kRaiseMinus) p.tilt = -1;
    }
    // the Nunchuk's stick from keys (kStick << 0..3 are free among the Remote's bits)
    {
        auto dir = [&](int i) { return p.buttons & (kStick << i) ? 1.0f : 0.0f; };
        p.sx = dir(3) - dir(2);
        p.sy = dir(0) - dir(1);
        if (p.sx && p.sy) { p.sx *= 0.7071f; p.sy *= 0.7071f; }
        if (p.buttons & kWalk) { p.sx *= 0.5f; p.sy *= 0.5f; }
    }
    p.buttons &= ~(kRaisePlus | kRaiseMinus | kWalk | (kStick * 0xF));
    int ww = 0, wh = 0;
    SDL_GetWindowSize(win, &ww, &wh);                        // mouse coordinates are in window units
    if (ww > 0 && wh > 0 && (SDL_GetWindowFlags(win) & SDL_WINDOW_MOUSE_FOCUS)) {
        // -1..1 spans the picture as present() shows it, so that the game's
        // cursor lands under the mouse
        Rect r = picture_rect((float)ww, (float)wh);
        p.x = (mx - r.x) / r.w * 2 - 1;
        p.y = (my - r.y) / r.h * 2 - 1;
        p.pointer = p.x >= -1 && p.x <= 1 && p.y >= -1 && p.y <= 1;
    }
    // over the picture the game draws its own cursor, as on the Wii
    static bool hidden = false;
    if (p.pointer != hidden) {
        hidden = p.pointer;
        if (hidden) SDL_HideCursor(); else SDL_ShowCursor();
    }
    // WIIKIT_PAD="45:A 50.5:@0.2,-0.1 51:A": at each time (seconds from
    // start) press buttons for 150 ms (A B 1 2 + - H U D L R, X = shake), or
    // move the pointer, which stays: reproducible runs for debugging
    static const char* script = script_text("WIIKIT_PAD");
    uint32_t scripted = 0;
    static const Clock::time_point t0 = Clock::now();
    static float sx = 0, sy = 0;
    static bool spointer = false;
    float stk[4] = {0, 0, 0, 0};
    if (script) {
        double t = std::chrono::duration<double>(Clock::now() - t0).count();
        // WIIKIT_PAD_LOOP="52,32": from second 52 on, the 32 seconds after it over and over (long runs)
        static const char* loop = std::getenv("WIIKIT_PAD_LOOP");
        static double from = 0, every = 0;
        static const bool loops = loop && std::sscanf(loop, "%lf,%lf", &from, &every) == 2 && every > 0;
        if (loops && t > from) t = from + std::fmod(t - from, every);
        for (const char* q = script; *q;) {
            char* e;
            double at = std::strtod(q, &e);
            if (e == q || *e != ':') break;
            q = e + 1;
            if (*q == '@') {
                float x = std::strtof(q + 1, &e), y = std::strtof(e + 1, &e);
                if (t >= at) { sx = x; sy = y; spointer = true; }
                q = e;
            } else if (*q == '<' || *q == '>') {           // the Classic's left or right stick, which stays: 60:<0,1 65:<0,0
                int k = *q == '<' ? 0 : 2;
                float x = std::strtof(q + 1, &e), y = std::strtof(e + 1, &e);
                if (t >= at) { stk[k] = x; stk[k + 1] = y; }
                q = e;
            } else {
                const char* until = q;                     // lrzZ: the Classic's L, R, ZL, ZR; 30:zA~2.5 holds them for 2.5 seconds
                while (*until && *until != ' ' && *until != '~') ++until;
                const double held = *until == '~' ? std::strtod(until + 1, nullptr) : 0.15;
                for (; *q && *q != ' '; ++q) {
                    if (q >= until) continue;
                    if (const char* n = std::strchr("lrzZ", *q); n && t >= at && t < at + held) {
                        static const uint32_t bits[] = {CL_L, CL_R, CL_ZL, CL_ZR};
                        cl |= bits[n - std::strchr("lrzZ", 'l')];
                    }
                    static const char names[] = "AB12+-HUDLR";
                    static const uint32_t bits[] = {0x0800, 0x0400, 0x0200, 0x0100, 0x0010, 0x1000,
                                                    0x8000, 0x0008, 0x0004, 0x0001, 0x0002};
                    const char* n = std::strchr(names, *q);
                    if (n && t >= at && t < at + held) scripted |= bits[n - names];
                    if (*q == 'X' && t >= at && t < at + held) p.shake = true;
                }
            }
            while (*q == ' ') ++q;
        }
        if (spointer && !p.pointer) { p.x = sx; p.y = sy; p.pointer = true; }
    }
    p.buttons |= scripted;
    // the Classic Controllers: channel 1 the keys, the mouse's buttons and
    // the script (its Remote buttons as the Classic's: 1 is X, 2 is Y),
    // merged with its pad unless Input says one of them; the others their pads
    ClassicState c[4];
    int mode = input_mode();
    if (mode != INPUT_MODE_PAD || script) {
        static const uint32_t from_remote[][2] = {{0x0800, CL_A}, {0x0400, CL_B}, {0x0200, CL_X}, {0x0100, CL_Y},
                                                  {0x0010, CL_PLUS}, {0x1000, CL_MINUS}, {0x8000, CL_HOME},
                                                  {0x0008, CL_UP}, {0x0004, CL_DOWN}, {0x0001, CL_LEFT}, {0x0002, CL_RIGHT}};
        for (auto& m : from_remote)
            if (scripted & m[0]) cl |= m[1];
        ClassicState& k = c[0];
        k.connected = true;
        k.buttons = cl & 0xFFFF;
        auto dir = [&](int i) { return cl & (kStick << i) ? 1.0f : 0.0f; };
        k.lx = dir(3) - dir(2);
        k.ly = dir(0) - dir(1);
        k.rx = dir(7) - dir(6);
        k.ry = dir(4) - dir(5);
        if (k.lx && k.ly) { k.lx *= 0.7071f; k.ly *= 0.7071f; }
        if (k.rx && k.ry) { k.rx *= 0.7071f; k.ry *= 0.7071f; }
        if (stk[0] || stk[1]) { k.lx = stk[0]; k.ly = stk[1]; }
        if (stk[2] || stk[3]) { k.rx = stk[2]; k.ry = stk[3]; }
        k.lt = k.buttons & CL_L ? 1.0f : 0.0f;
        k.rt = k.buttons & CL_R ? 1.0f : 0.0f;
    }
    for (int i = 0; i < 4; ++i)
        if (chan_pad[i] && !(i == 0 && mode == INPUT_MODE_KEYBOARD)) merge(c[i], classic_from_pad(chan_pad[i]));
    {
        std::lock_guard<std::mutex> lk(touch_mx);
        if (touch_now.connected) {
            ClassicState s = touch_now;                // (its buttons: video_classic_look)
            s.buttons = 0; s.lt = s.rt = 0;
            merge(c[0], s);
        }
    }
    update_rumble();
    // WIIKIT_PADLOG=1: what the game's controller is told, at each change (tests of a device's own buttons)
    static const bool tell = std::getenv("WIIKIT_PADLOG") != nullptr;
    if (tell) {
        static uint32_t was = 0;
        static int stick_was = 0;
        static const struct { uint32_t bit; const char* name; } names[] = {
            {CL_A, "A"}, {CL_B, "B"}, {CL_X, "X"}, {CL_Y, "Y"}, {CL_L, "L"}, {CL_R, "R"}, {CL_ZL, "ZL"}, {CL_ZR, "ZR"},
            {CL_PLUS, "Plus"}, {CL_MINUS, "Minus"}, {CL_HOME, "Home"}, {CL_UP, "Up"}, {CL_DOWN, "Down"}, {CL_LEFT, "Left"}, {CL_RIGHT, "Right"}};
        ClassicState told = c[0];
        const int at = (std::hypot(c[0].lx, c[0].ly) > 0.5f ? 1 : 0) | (std::hypot(c[0].rx, c[0].ry) > 0.5f ? 2 : 0);
        { std::lock_guard<std::mutex> lk(touch_mx); if (touch_now.connected) told.buttons |= touch_now.buttons; }       // (told here, given to the game by the look)
        if (told.buttons != was || at != stick_was) {
            std::string s;
            for (auto& n : names) if (told.buttons & n.bit) s += std::string(" ") + n.name;
            rt_log("padlog:%s; left %.2f, %.2f; right %.2f, %.2f", s.empty() ? " nothing" : s.c_str(), told.lx, told.ly, told.rx, told.ry);
            was = told.buttons;
            stick_was = at;
        }
    }
    std::lock_guard<std::mutex> lk(pad_mx);
    pad = p;
    for (int i = 0; i < 4; ++i) classic[i] = c[i];
}

#ifdef __ANDROID__
bool ib_hold = std::getenv("WIIKIT_IBHOLD") && std::getenv("WIIKIT_IBHOLD")[0] == '1';
#else
bool ib_hold = !(std::getenv("WIIKIT_IBHOLD") && std::getenv("WIIKIT_IBHOLD")[0] == '0');
#endif
std::string ib_gaps;                                   // the flips of this second: retraces since the last one, ms since the frame was handed over
// The Last Story hands its frames over evenly and flips to each 33 ms later, but some flips come a retrace late (3 retraces,
// then 1: about 2.5 a second in the forest boss, 26 Dec). Then the frame lies there finished: it is shown when it is due,
// ahead of its flip. One frame at most, and back to VI's own if the flip does not come. WIIKIT_IBAHEAD=0: never.
const bool ib_ahead = !(std::getenv("WIIKIT_IBAHEAD") && std::getenv("WIIKIT_IBAHEAD")[0] == '0');
constexpr double DUE_MS = 25;                          // since it was handed over: two retraces, less a half for the jitter
// A game at 60: it flips at the retrace, just as the renderer looks. Now and then the renderer was first: the old picture once more, and at the next
// retrace the game was one further (1 to 2 a second never seen, Pocket 6, 29 Dec). So a frame that was handed over before the retrace is shown at
// it, flipped to or not.
std::atomic<bool> sixty_on{false};
std::atomic<Clock::rep> retrace_at{0};                 // when the last retrace was
// The picture for this retrace. With in-between frames on, a flip shows the
// halfway picture first, and the frame itself from the next retrace on.
const Tex* picture() {
    static uint64_t shown = 0;                         // the frame VI last flipped to
    static uint32_t since = 0;                         // retraces since that flip
    static bool real_shown = false;
    static const Tex* last = nullptr;
    static int quick = 0;
    static uint32_t shown_at = 0;                      // its XFB
    static uint64_t flipped = 0;                       // the newest flip seen, and the retraces since
    static uint32_t flip_age = 0;
    static uint64_t order = 0;                         // of the last picture: twice its frame, one less for a halfway one
    // WIIKIT_IBHOLD=0: no picture is held back for a flip that comes early. Up
    // to a retrace less delay, and a few of the game's pictures a second go
    // unseen. On Android that is how it is unless the settings say otherwise.
    const bool hold = ib_hold, sixty = sixty_on.load(std::memory_order_relaxed);
    if (sixty) ib_fast = true;
    auto real = [&](const Tex* t) {                    // the frame `shown` itself, for the first time
        real_shown = true;
        ++ibs.reals;
        if (2 * shown < order) ++ibs.back;
        order = 2 * shown;
        if (auto h = handed.find(shown); h != handed.end()) {
            ibs.wait_ms += std::chrono::duration<double, std::milli>(Clock::now() - h->second).count();
            ++ibs.waits;
        }
        for (auto h = handed.begin(); h != handed.end();) h = h->first <= shown ? handed.erase(h) : std::next(h);
        return last = t;
    };
    auto it = xfbs.find(xfb_addr.load());
    if (it == xfbs.end()) it = xfbs.find(last_xfb);
    if (it == xfbs.end()) return nullptr;
    ++ibs.retraces;
    ++since;
    uint64_t s = xfb_serial[it->first];
    static uint64_t ahead = 0, refused = 0;            // the frame shown ahead of its flip; one whose flip never came
    static uint32_t ahead_at = 0, ahead_age = 0;
    if (ahead && s < ahead) {
        auto a = xfbs.find(ahead_at);
        if (++ahead_age > 6 || !(ib_on || sixty)) { ++ibs.never; refused = ahead; ahead = 0; shown = 0; order = 0; }
        else if (a != xfbs.end() && xfb_serial[ahead_at] == ahead) { it = a; s = ahead; }
    } else {
        ahead = 0;
        if (sixty ? s == flipped && s == shown                                                   // no flip at this retrace
                  : ib_ahead && ib_on && !ib_fast && s == flipped && s == shown && flip_age >= 1) {      // two retraces since, and no flip
            uint64_t next = ~0ull;
            uint32_t at = 0;
            for (const auto& [addr, n] : xfb_serial) if (n > s && n < next) next = n, at = addr;
            auto a = xfbs.find(at);
            auto h = handed.find(next);
            if (next != ~0ull && next != refused && a != xfbs.end() && a->second.name && h != handed.end() &&
                (sixty ? h->second.time_since_epoch().count() <= retrace_at.load(std::memory_order_relaxed)
                       : std::chrono::duration<double, std::milli>(Clock::now() - h->second).count() >= DUE_MS)) {
                ahead = next; ahead_at = at; ahead_age = 0;
                it = a; s = next;
                ++ibs.ahead;
            }
        }
    }
    if (s < shown && last) {                           // flipped to, not drawn yet: the last picture stays
        ++ibs.late;
        return last;
    }
    ++flip_age;
    if (s != flipped) {
        if (g_vperf_on && ib_gaps.size() < 400) {
            auto h = handed.find(s);
            ib_gaps += " " + std::to_string(std::min(flip_age, 9u)) + "/" + (h == handed.end() ? "-" : std::to_string((int)std::chrono::duration<double, std::milli>(Clock::now() - h->second).count()));
        }
        quick = flip_age <= 1 ? quick + 1 : 0;
        ib_fast = sixty || (quick >= 2 && !ib_force);               // a game at 60 frames a second leaves no room
        flipped = s;
        flip_age = 0;
    }
    if (hold && s != shown && ib_on && !ib_fast && !real_shown && since == 1) {
        // The next flip is here and this frame itself not shown yet: it is now,
        // and the flip counts from the next retrace. Flips come unevenly (three
        // retraces, then one); behind by one, the pictures come evenly, until a
        // long gap makes up for it. (The game may have drawn into that XFB
        // again already: then its last picture is in `kept`.)
        const Tex* o = xfb_serial[shown_at] == shown ? &xfbs[shown_at] : kept[shown_at].serial == shown ? &kept[shown_at].t : nullptr;
        if (o && o->name) { ++ibs.held; return real(o); }
    }
    if (s != shown) {
        shown = s;
        shown_at = it->first;
        since = 0;
        real_shown = false;
        auto m = mids.find(it->first);
        if (ib_on && m != mids.end() && m->second.serial == s) {
            ++ibs.betweens;
            ++ibs.split_n;
            if (2 * s - 1 < order) ++ibs.back;
            order = 2 * s - 1;
            return last = &m->second.t;
        }
    }
    if (!real_shown) return real(&it->second);
    return last = &it->second;
}
// WIIKIT_RECORD=command: each retrace's picture as raw RGBA, bottom row
// first, down a pipe to the command (ffmpeg): what is shown, picture by picture.
// %dx%d in it becomes the window's size.
void record(int w, int h) {
    static const char* cmd = std::getenv("WIIKIT_RECORD");
    if (!cmd || (g_es && !g_gles.buffer_storage)) return;
    static const double from = std::getenv("WIIKIT_RECORD_FROM") ? std::atof(std::getenv("WIIKIT_RECORD_FROM")) : 0;
    static const Clock::time_point t0 = Clock::now();
    if (std::chrono::duration<double>(Clock::now() - t0).count() < from) return;
    constexpr int RING = 6;
    static GLuint pbo[RING];
    static uint8_t* mem[RING];
    static int rw = 0, rh = 0;
    static uint64_t n = 0;
    static std::mutex mx;
    static std::condition_variable cv;
    static std::deque<std::vector<uint8_t>> out;
    size_t size = (size_t)w * h * 4;
    if (!rw) {
        rw = w; rh = h;
        glCreateBuffers(RING, pbo);
        const GLbitfield map = GL_MAP_READ_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
        for (int i = 0; i < RING; ++i) {
            glNamedBufferStorage(pbo[i], (GLsizeiptr)size, nullptr, map);
            mem[i] = static_cast<uint8_t*>(glMapNamedBufferRange(pbo[i], 0, (GLsizeiptr)size, map));
        }
        std::string c = cmd, dim = std::to_string(w) + "x" + std::to_string(h);
        if (size_t at = c.find("%dx%d"); at != std::string::npos) c.replace(at, 5, dim);
        rt_log("video: the recording begins at %.3f s", (double)SDL_GetTicksNS() / 1e9);
        std::thread([c] {
            FILE* f = _popen(c.c_str(), "wb");
            if (!f) { rt_log("video: WIIKIT_RECORD does not start"); return; }
            for (;;) {
                std::vector<uint8_t> d;
                {
                    std::unique_lock<std::mutex> lk(mx);
                    cv.wait(lk, [] { return !out.empty(); });
                    d = std::move(out.front());
                    out.pop_front();
                }
                if (d.empty()) { _pclose(f); record_closed = true; return; }
                std::fwrite(d.data(), 1, d.size(), f);
            }
        }).detach();
        record_stop = [] { { std::lock_guard<std::mutex> lk(mx); out.push_back({}); } cv.notify_one(); };
    }
    if (w != rw || h != rh) return;
    int i = (int)(n % RING);
    if (n >= RING) {                                   // this buffer's picture is six retraces old: read by now
        std::vector<uint8_t> d(mem[i], mem[i] + size);
        { std::lock_guard<std::mutex> lk(mx); if (out.size() < 120) out.push_back(std::move(d)); else ++record_lost; }
        cv.notify_one();
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo[i]);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    ++n;
}

void record_frame(bool between) {
    static GLuint fbo = 0, src = 0, tex = 0;
    static int w = 0, h = 0;
    if (!fbo) {
        SDL_GetWindowSizeInPixels(win, &w, &h);
        glCreateFramebuffers(1, &fbo);
        glCreateFramebuffers(1, &src);
        glCreateTextures(GL_TEXTURE_2D, 1, &tex);
        glTextureStorage2D(tex, 1, GL_RGBA8, w, h);
        glNamedFramebufferTexture(fbo, GL_COLOR_ATTACHMENT0, tex, 0);
    }
    GLint reading = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &reading);
    GLboolean cut = glIsEnabled(GL_SCISSOR_TEST);
    glDisable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
    Rect r = picture_rect((float)w, (float)h);
    int dx = (int)std::lround(r.x), dy = (int)std::lround(r.y), dw = (int)std::lround(r.w), dh = (int)std::lround(r.h);
    for (int k = 0; k < 2; ++k) {
        const Tex& t = k == 0 && between ? mids[last_xfb].t : xfbs[last_xfb];
        glNamedFramebufferTexture(src, GL_COLOR_ATTACHMENT0, t.name, 0);
        glBlitNamedFramebuffer(src, fbo, 0, 0, t.w, t.h, dx, dy + dh, dx + dw, dy, GL_COLOR_BUFFER_BIT, GL_LINEAR);
        record(w, h);
    }
    if (cut) glEnable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)reading);
}
#ifdef _WIN32
#define CPU_ALL "whole PC"
#else
#define CPU_ALL "renderer's thread"
#endif
// The processor time used since the last call: this process's, in cores, and
// the whole computer's share. A measurement on a busy computer says so.
void cpu_use(double s, double& cores, double& all) {
    cores = all = 0;
#ifdef _WIN32
    static uint64_t p0 = 0, i0 = 0, t0 = 0;
    FILETIME c, e, k, u, idle;
    auto n = [](const FILETIME& f) { return (uint64_t)f.dwHighDateTime << 32 | f.dwLowDateTime; };
    if (!GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) return;
    uint64_t p = n(k) + n(u);
    if (!GetSystemTimes(&idle, &k, &u)) return;
    uint64_t i = n(idle), t = n(k) + n(u);             // the kernel's time counts the idle time
    if (t0 && t > t0) { cores = (double)(p - p0) / 1e7 / s; all = 100.0 * (1.0 - (double)(i - i0) / (double)(t - t0)); }
    p0 = p; i0 = i; t0 = t;
#else
    // an app does not see the others: in place of the whole computer, this thread (the renderer) in percent of one core
    static double p0 = 0, r0 = 0;
    auto now = [](clockid_t c) { timespec t{}; clock_gettime(c, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; };
    const double p = now(CLOCK_PROCESS_CPUTIME_ID), r = now(CLOCK_THREAD_CPUTIME_ID);
    if (p0 > 0) { cores = (p - p0) / s; all = 100.0 * (r - r0) / s; }
    p0 = p; r0 = r;
#endif
}

void ib_report(double s) {
    double cores, all;
    cpu_use(s, cores, all);
    double f = std::max(1, ibs.reals), drawn = std::max(1, ibs.skips[0]);
    rt_note("pictures: %.1f new a second (%.1f frames, %.1f between) in %.1f retraces; frame handed over to shown %.1f ms; "
           "GPU a frame: %.2f ms, between %.2f, presenting %.2f; longest gap %.1f ms; CPU %.2f cores, " CPU_ALL " %.0f%%", (ibs.reals + ibs.betweens) / s, ibs.reals / s, ibs.betweens / s,
           ibs.retraces / s, ibs.waits ? ibs.wait_ms / ibs.waits : 0.0, ibs.gpu_ms[0] / f, ibs.gpu_ms[1] / drawn, ibs.gpu_ms[2] / f, ibs.gap_ms, cores, all);
    if (ibs.waits) rt_note("delay: drawn %.1f ms after it was handed over, shown %.1f; a picture between came first for %d of %d", ibs.drawn_ms / std::max(1, ibs.drawn_n), ibs.wait_ms / ibs.waits, ibs.split_n, ibs.waits);
    rt_note("flips:%s", ib_gaps.c_str());
    ib_gaps.clear();
    if (ib_on && ibs.frames)
        rt_note("between: %d of %d frames; left out: %d first, %d flat, %d cut, %d unmatched, %d at 60, %d too big, %d behind, %d in cutscenes; not ready %d, held a retrace %d, ahead of the flip %d (which never came %d), shown out of order %d; "
               "3D draws %.0f a frame: %.1f%% matched (%.1f%% exact), %.1f%% with the camera, %.1f%% left; vertices %.1f%%; %.0f draws reshaped; into textures %d of %d; "
               "matching %.2f ms, drawing again %.2f ms; turn %.3f, motion %.3f; running %d in %d frames, leapt %d", ibs.skips[0], ibs.frames, ibs.skips[1], ibs.skips[2], ibs.skips[3],
               ibs.skips[4], ibs.skips[5], ibs.skips[6], ibs.skips[7], ibs.skips[8], ibs.late, ibs.held, ibs.ahead, ibs.never, ibs.back, ibs.solid / drawn, 100.0 * (ibs.exact + ibs.similar) / std::max(1, ibs.solid),
               100.0 * ibs.exact / std::max(1, ibs.solid), 100.0 * ibs.camera / std::max(1, ibs.solid), 100.0 * ibs.left / std::max(1, ibs.solid),
               100.0 * (double)ibs.verts_matched / (double)std::max<uint64_t>(1, ibs.verts), ibs.bent / drawn, ibs.ortho_matched, ibs.ortho,
               ibs.match_ms / ibs.frames, ibs.replay_ms / drawn, ibs.turn, ibs.jump, ibs.running, ibs.running_in, ibs.leapt);
    ibs = IbStats{};
}

// WIIKIT_PIXELSHIFT=1, for OLED screens: the whole picture sits up to two
// pixels off its place, elsewhere every three minutes, so that the edges of
// what always stays put (health bars, a map) do not wear the same pixels. Off
// as it is, and never while pictures are taken, to be compared. A number above
// 1: that many seconds instead (tests).
void pixel_shift(int& dx, int& dy) {
    static const int every = [] { const char* e = std::getenv("WIIKIT_PIXELSHIFT"); int n = e ? std::atoi(e) : 0; return n == 1 ? 180 : n; }();
    if (every <= 0 || opt.dump_dir) return;
    static const int8_t at[][2] = {{0, 0}, {1, 0}, {2, 1}, {1, 2}, {0, 1}, {-1, 2}, {-2, 1}, {-1, 0}, {-2, -1}, {-1, -2}, {0, -1}, {1, -2}, {2, -1}};
    static const Clock::time_point t0 = Clock::now();
    const size_t k = (size_t)(std::chrono::duration<double>(Clock::now() - t0).count() / every) % std::size(at);
    static size_t was = 0;
    if (k != was) { was = k; rt_log("video: the picture moved to %d, %d", at[k][0], at[k][1]); }
    dx += at[k][0];
    dy += at[k][1];
}

// ---- the last pictures, for a report -----------------------------------------------------------
// Small copies of what was shown: the last 60 pictures one by one, in-between ones marked, and one
// each 1/6 s of the ten seconds before. Asked for (video_report), they are read back a few at a time
// while the game goes on, and handed to the port's sink on a thread of its own; then the last picture
// as it is on the screen, and `done`. Off unless the port asks (WIIKIT_KEEP=1).
constexpr int KEEP_W = 640, KEEP_H = 360, KEEP_FINE = 60, KEEP_WIDE = 60;
struct Kept { GLuint tex = 0; double at = -1; bool between = false; };
Kept keep_fine[KEEP_FINE], keep_wide[KEEP_WIDE];
uint64_t keep_n = 0, keep_wide_n = 0;
bool keep_on = [] { const char* e = std::getenv("WIIKIT_KEEP"); return e && *e == '1'; }();
std::mutex report_mx;
std::string report_want;                               // a report's folder, not begun yet
std::string picture_want;                              // one small picture of the screen goes there (video_picture)
VideoPictureSink report_sink = nullptr;
void (*report_done)(const std::string& dir, int pictures) = nullptr;

struct ReportPicture { std::string dir, name; int w, h; std::vector<uint8_t> px; };   // px empty: the report's end
void report_write(ReportPicture&& p) {
    static std::mutex mx;
    static std::condition_variable cv;
    static std::deque<ReportPicture> todo;
    static std::once_flag once;
    std::call_once(once, [] {
        std::thread([] {
            int n = 0;
            for (;;) {
                ReportPicture p;
                {
                    std::unique_lock<std::mutex> lk(mx);
                    cv.wait(lk, [] { return !todo.empty(); });
                    p = std::move(todo.front());
                    todo.pop_front();
                }
                if (p.px.empty()) { if (report_done) report_done(p.dir, n); rt_log("report: %d pictures in %s", n, p.dir.c_str()); n = 0; continue; }
                const std::string path = p.dir + "/" + p.name;
                if (p.name == "picture") --n;                              // (not one of a report's)
                if (report_sink ? report_sink(path, p.w, p.h, p.px.data()) : (write_png(path + ".png", p.w, p.h, p.px.data()), true)) ++n;
            }
        }).detach();
    });
    { std::lock_guard<std::mutex> lk(mx); todo.push_back(std::move(p)); }
    cv.notify_one();
}

// after a picture's present: into the ring, or one step of a report
void keep_picture(const Tex* shown, bool fresh, bool between, int, int) {
    if (!keep_on) return;
    static GLuint src = 0, dst = 0;
    static const Clock::time_point t0 = Clock::now();
    static std::vector<std::pair<Kept, bool>> left;     // what the report still reads: the picture, and whether of the fine ring
    static std::string dir;
    static bool busy = false;
    static double asked = 0;
    const double now = std::chrono::duration<double>(Clock::now() - t0).count();
    if (!src) {
        glCreateFramebuffers(1, &src);
        glCreateFramebuffers(1, &dst);
        for (auto* ring : {keep_fine, keep_wide})
            for (int i = 0; i < (ring == keep_fine ? KEEP_FINE : KEEP_WIDE); ++i) {
                glCreateTextures(GL_TEXTURE_2D, 1, &ring[i].tex);
                glTextureStorage2D(ring[i].tex, 1, GL_RGB565, KEEP_W, KEEP_H);
            }
    }
    if (shown) {
        std::string to;
        { std::lock_guard<std::mutex> lk(report_mx); to.swap(picture_want); }
        if (!to.empty()) {
            GLint was = 0;
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &was);
            static GLuint small = 0;
            if (!small) { glCreateTextures(GL_TEXTURE_2D, 1, &small); glTextureStorage2D(small, 1, GL_RGB565, KEEP_W / 2, KEEP_H / 2); }
            glNamedFramebufferTexture(src, GL_COLOR_ATTACHMENT0, shown->name, 0);
            glNamedFramebufferTexture(dst, GL_COLOR_ATTACHMENT0, small, 0);
            glBlitNamedFramebuffer(src, dst, 0, 0, shown->w, shown->h, 0, 0, KEEP_W / 2, KEEP_H / 2, GL_COLOR_BUFFER_BIT, GL_LINEAR);
            std::vector<uint8_t> px((size_t)(KEEP_W / 2) * (KEEP_H / 2) * 4);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, dst);
            glReadPixels(0, 0, KEEP_W / 2, KEEP_H / 2, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
            glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)was);
            report_write({to, "picture", KEEP_W / 2, KEEP_H / 2, std::move(px)});
        }
    }
    if (!busy) {
        std::lock_guard<std::mutex> lk(report_mx);
        if (!report_want.empty()) {
            busy = true;
            asked = now;
            dir.swap(report_want);
            report_want.clear();
            left.clear();
            for (const Kept& k : keep_wide) if (k.at >= 0) left.push_back({k, false});
            for (const Kept& k : keep_fine) if (k.at >= 0) left.push_back({k, true});
            std::sort(left.begin(), left.end(), [](auto& a, auto& b) { return a.first.at > b.first.at; });    // read from the back
        }
    }
    GLint reading = 0;
    if (busy) {                                        // the rings stand still until all is read
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &reading);
        if (shown && asked == now) {                   // first the picture on the screen, as large as it is drawn
            std::vector<uint8_t> px((size_t)shown->w * shown->h * 4);
            glNamedFramebufferTexture(src, GL_COLOR_ATTACHMENT0, shown->name, 0);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, src);
            glReadPixels(0, 0, shown->w, shown->h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
            for (size_t i = 3; i < px.size(); i += 4) px[i] = 255;
            report_write({dir, "0-on-the-screen", shown->w, shown->h, std::move(px)});
        }
        for (int k = 0; k < 2 && !left.empty(); ++k) {
            const auto [p, fine] = left.back();
            left.pop_back();
            std::vector<uint8_t> px((size_t)KEEP_W * KEEP_H * 4);
            glNamedFramebufferTexture(src, GL_COLOR_ATTACHMENT0, p.tex, 0);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, src);
            glReadPixels(0, 0, KEEP_W, KEEP_H, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
            char name[64];
            std::snprintf(name, sizeof name, "%s-%06.3f-s-before%s", fine ? "2" : "1", std::max(0.0, asked - p.at), p.between ? "-between" : "");
            report_write({dir, name, KEEP_W, KEEP_H, std::move(px)});
        }
        glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)reading);
        if (left.empty()) { report_write({dir, "", 0, 0, {}}); busy = false; }
        return;
    }
    if (!fresh || !shown) return;
    static uint32_t wide_at = 0;
    const bool wide = retraces.load() - wide_at >= 10;
    if (wide) wide_at = retraces.load();
    Kept& k = wide ? keep_wide[keep_wide_n++ % KEEP_WIDE] : keep_fine[keep_n++ % KEEP_FINE];
    k.at = now;
    k.between = between;
    glNamedFramebufferTexture(src, GL_COLOR_ATTACHMENT0, shown->name, 0);
    glNamedFramebufferTexture(dst, GL_COLOR_ATTACHMENT0, k.tex, 0);
    glBlitNamedFramebuffer(src, dst, 0, 0, shown->w, shown->h, 0, 0, KEEP_W, KEEP_H, GL_COLOR_BUFFER_BIT, GL_LINEAR);
}

// small ones for the slowdown recorder, two a second; read back only when a recording is over
GLuint slow_src = 0, slow_dst = 0, slow_tex[SLOW_PICTURES];
void slow_read(int s) {
    static std::vector<uint8_t> px((size_t)KEEP_W * KEEP_H * 4);
    GLint was = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &was);
    glNamedFramebufferTexture(slow_src, GL_COLOR_ATTACHMENT0, slow_tex[s], 0);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, slow_src);
    glReadPixels(0, 0, KEEP_W, KEEP_H, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)was);
    slow_picture_read(s, KEEP_W, KEEP_H, px.data());
}
void slow_pictures(const Tex* shown) {
    if (const int s = shown ? slow_picture_slot() : -1; s >= 0) {
        GLuint& src = slow_src; GLuint& dst = slow_dst; GLuint (&tex)[SLOW_PICTURES] = slow_tex;
        if (!src) {
            glCreateFramebuffers(1, &src);
            glCreateFramebuffers(1, &dst);
            for (GLuint& t : tex) { glCreateTextures(GL_TEXTURE_2D, 1, &t); glTextureStorage2D(t, 1, GL_RGB565, KEEP_W, KEEP_H); }
        }
        glNamedFramebufferTexture(src, GL_COLOR_ATTACHMENT0, shown->name, 0);
        glNamedFramebufferTexture(dst, GL_COLOR_ATTACHMENT0, tex[s], 0);
        glBlitNamedFramebuffer(src, dst, 0, 0, shown->w, shown->h, 0, 0, KEEP_W, KEEP_H, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    }
    if (const int s = slow_picture_wanted(); s >= 0) slow_read(s);
}
// The game is about to stand still, or ends: what a recording still wants is read at once.
void slow_pictures_rest(int most) {
    const auto t = Clock::now();
    for (int s; slow_pictures_due(s) && Clock::now() - t < std::chrono::milliseconds(most);) if (s >= 0) slow_read(s); else SDL_Delay(2);
}

void present() {
    ++cnt.presents;
    std::optional<GpuScope> gpu(std::in_place, 2);
    if (g_vk) vkgl_present_begin();
    int ww = 0, wh = 0;
    SDL_GetWindowSizeInPixels(win, &ww, &wh);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(1, 1, 1, 1);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    const int was_reals = ibs.reals, was_betweens = ibs.betweens;
    const Tex* shown = picture();
    const bool fresh = ibs.reals != was_reals || ibs.betweens != was_betweens, middle = ibs.betweens != was_betweens;
    if (shown && ww > 0 && wh > 0) {
        const Tex& t = *shown;
        Rect r = picture_rect((float)ww, (float)wh);
        int dx = (int)std::lround(r.x), dy = (int)std::lround(r.y);
        int dw = (int)std::lround(r.w), dh = (int)std::lround(r.h);
        pixel_shift(dx, dy);
        if (g_vk) vkgl_show(t.name, dx, dy, dw, dh, ww, wh);
        else glNamedFramebufferTexture(copy_fbo, GL_COLOR_ATTACHMENT0, t.name, 0);
        if (!g_vk) glBlitNamedFramebuffer(copy_fbo, 0, 0, 0, t.w, t.h, dx, dy + dh, dx + dw, dy,   // top row first
                               GL_COLOR_BUFFER_BIT, GL_LINEAR);
    }
    // WIIKIT_DUMP_FROM="32,37": pictures only between these seconds (many, close together)
    static const char* span = std::getenv("WIIKIT_DUMP_FROM");
    static double from = 0, to = 1e9;
    static const bool spanned = span && std::sscanf(span, "%lf,%lf", &from, &to) == 2;
    static const Clock::time_point dump_t0 = Clock::now();
    const double dump_at = spanned ? std::chrono::duration<double>(Clock::now() - dump_t0).count() : 0;
    if (opt.dump_dir && (!spanned || (dump_at >= from && dump_at < to)) && cnt.presents % (uint64_t)opt.dump_every == 0 && ww > 0 && wh > 0) {
        std::vector<uint8_t> px((size_t)ww * wh * 4), flip(px.size());   // the window, as shown
        glReadPixels(0, 0, ww, wh, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
        for (int y = 0; y < wh; ++y)
            std::memcpy(&flip[(size_t)y * ww * 4], &px[(size_t)(wh - 1 - y) * ww * 4], (size_t)ww * 4);
        char name[64];
        std::snprintf(name, sizeof name, "/frame_%06llu.png", (unsigned long long)cnt.presents);
        write_png(std::string(opt.dump_dir) + name, ww, wh, flip.data());
    }
    keep_picture(shown, fresh, middle, ww, wh);
    slow_pictures(shown);
    gpu.reset();
    if (ww > 0 && wh > 0 && !rec_each) record(ww, wh);
    if (g_vk) { vkgl_present(); below_present(); }
    else SDL_GL_SwapWindow(win);
    static Clock::time_point last = Clock::now();
    auto now = Clock::now();
    ibs.gap_ms = std::max(ibs.gap_ms, std::chrono::duration<double, std::milli>(now - last).count());
    last = now;
}

void setup() {
    if (!g_vk) glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
    glDisable(GL_DITHER);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);

    make_efb(efb_fbo, efb_col, efb_dep);
    if (glCheckNamedFramebufferStatus(efb_fbo, GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        rt_die("video: the EFB framebuffer is incomplete");
    glCreateFramebuffers(1, &copy_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, efb_fbo);
    glClearColor(0, 0, 0, 1);
    glClearDepth(1.0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    if (g_vk) return;                                  // the rest is vkgl.cpp's

    glCreateBuffers(1, &vbo);
    const GLbitfield map = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
    glNamedBufferStorage(vbo, VBO_CAP, nullptr, map);
    vbo_mapped = !g_es || g_gles.buffer_storage;
    if (vbo_mapped) vbo_ptr = static_cast<uint8_t*>(glMapNamedBufferRange(vbo, 0, VBO_CAP, map));
    else vbo_ptr = static_cast<uint8_t*>(std::malloc(VBO_CAP));
    if (g_es && vbo_mapped) {
        GLint al = 256;
        glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &al);
        uni_align = (size_t)std::max(16, al);
        glCreateBuffers(1, &uni_buf);
        glNamedBufferStorage(uni_buf, UNI_CAP, nullptr, map);
        uni_ptr = static_cast<uint8_t*>(glMapNamedBufferRange(uni_buf, 0, UNI_CAP, map));
        if (!uni_ptr) rt_die("video: the uniform buffer cannot be mapped");
    }
    if (!vbo_ptr) rt_die("video: the vertex buffer cannot be mapped");
    std::vector<uint32_t> qi;
    for (uint32_t k = 0; k < 0x10000 / 4; ++k)
        for (uint32_t d : {0u, 1u, 2u, 0u, 2u, 3u}) qi.push_back(4 * k + d);
    glCreateBuffers(1, &quad_ibo);
    glNamedBufferStorage(quad_ibo, qi.size() * 4, qi.data(), 0);
    glCreateVertexArrays(1, &vao);
    glCreateVertexArrays(1, &empty_vao);
    glVertexArrayVertexBuffer(vao, 0, vbo, 0, sizeof(GVtx));
    glVertexArrayElementBuffer(vao, quad_ibo);
    struct A { GLuint loc; int n; GLenum type; bool norm, integer; size_t off; };
    const A attrs[] = {{0, 3, GL_FLOAT, false, false, offsetof(GVtx, pos)},
                       {1, 3, GL_FLOAT, false, false, offsetof(GVtx, nrm)},
                       {2, 3, GL_FLOAT, false, false, offsetof(GVtx, bin)},
                       {3, 3, GL_FLOAT, false, false, offsetof(GVtx, tan)},
                       {4, 4, GL_UNSIGNED_BYTE, true, false, offsetof(GVtx, col)},
                       {5, 4, GL_UNSIGNED_BYTE, true, false, offsetof(GVtx, col) + 4},
                       {6, 4, GL_FLOAT, false, false, offsetof(GVtx, tc)},
                       {7, 4, GL_FLOAT, false, false, offsetof(GVtx, tc) + 16},
                       {8, 4, GL_FLOAT, false, false, offsetof(GVtx, tc) + 32},
                       {9, 4, GL_FLOAT, false, false, offsetof(GVtx, tc) + 48},
                       {10, 4, GL_UNSIGNED_BYTE, false, true, offsetof(GVtx, mtx)},
                       {11, 4, GL_UNSIGNED_BYTE, false, true, offsetof(GVtx, mtx) + 4},
                       {12, 4, GL_UNSIGNED_BYTE, false, true, offsetof(GVtx, mtx) + 8}};
    glCreateVertexArrays(1, &vao_small);
    glVertexArrayVertexBuffer(vao_small, 0, vbo, 0, sizeof(SVtx));
    glVertexArrayElementBuffer(vao_small, quad_ibo);
    const A small[] = {{0, 3, GL_FLOAT, false, false, offsetof(SVtx, pos)},
                       {1, 3, GL_FLOAT, false, false, offsetof(SVtx, nrm)},
                       {4, 4, GL_UNSIGNED_BYTE, true, false, offsetof(SVtx, col)},
                       {5, 4, GL_UNSIGNED_BYTE, true, false, offsetof(SVtx, col) + 4},
                       {6, 4, GL_FLOAT, false, false, offsetof(SVtx, tc)},
                       {10, 4, GL_UNSIGNED_BYTE, false, true, offsetof(SVtx, mtx)},
                       {11, 4, GL_UNSIGNED_BYTE, false, true, offsetof(SVtx, mtx) + 4},
                       {12, 4, GL_UNSIGNED_BYTE, false, true, offsetof(SVtx, mtx) + 8}};
    for (const A& a : small) {
        glEnableVertexArrayAttrib(vao_small, a.loc);
        if (a.integer) glVertexArrayAttribIFormat(vao_small, a.loc, a.n, a.type, (GLuint)a.off);
        else glVertexArrayAttribFormat(vao_small, a.loc, a.n, a.type, a.norm, (GLuint)a.off);
        glVertexArrayAttribBinding(vao_small, a.loc, 0);
    }
    for (GLuint loc : {2, 3, 7, 8, 9}) glVertexAttrib4f(loc, 0, 0, 0, 0);     // what it has not reads as 0
    for (const A& a : attrs) {
        glEnableVertexArrayAttrib(vao, a.loc);
        if (a.integer) glVertexArrayAttribIFormat(vao, a.loc, a.n, a.type, (GLuint)a.off);
        else glVertexArrayAttribFormat(vao, a.loc, a.n, a.type, a.norm, (GLuint)a.off);
        glVertexArrayAttribBinding(vao, a.loc, 0);
    }
    use_vao(vao);

    glCreateBuffers(1, &xf_ubo);
    glNamedBufferStorage(xf_ubo, g_es ? ES_XF_BYTES : sizeof xf, nullptr, GL_DYNAMIC_STORAGE_BIT);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, xf_ubo);
    glCreateBuffers(1, &ps_ubo);
    glNamedBufferStorage(ps_ubo, sizeof(PSUniforms), nullptr, GL_DYNAMIC_STORAGE_BIT);
    glBindBufferBase(GL_UNIFORM_BUFFER, 1, ps_ubo);
    glCreateSamplers(8, samplers);

    copy_prog = link(FULLSCREEN_VS, COPY_FS);
    if (!copy_prog) rt_die("video: the EFB copy program does not build");
    copy_rect_loc = glGetUniformLocation(copy_prog, "u_rect");
    copy_mode_loc = glGetUniformLocation(copy_prog, "u_mode");
}

// WIIKIT_REPLAY: draws the captured file and ends the program
uint64_t narrow_yes = 0, narrow_no = 0;
// WIIKIT_REPLAY_SMALL=1: a capture's GVtx draws as SVtx ones where nothing is
// lost by it, to compare the two ways on the same frames
std::vector<uint8_t> narrowed(const std::vector<uint8_t>& in) {
    std::vector<uint8_t> out;
    const uint8_t *p = in.data(), *end = p + in.size();
    auto copy = [&](const uint8_t* from) { out.insert(out.end(), from, p); };
    while (p < end) {
        const uint8_t* at = p;
        switch (*p++) {
        case VC_BP: p += 4; break;
        case VC_XF: { uint16_t n; std::memcpy(&n, p + 2, 2); p += 4 + 4u * n; break; }
        case VC_TEXBIND: case VC_TEXEFB: p += 5; break;
        case VC_FRAME: case VC_DRAWDONE: break;
        case VC_TEXDROP: p += 4; break;
        case VC_TEXUP: {
            p += 5;
            int w = rd<uint16_t>(p), h = rd<uint16_t>(p), levels = rd<uint8_t>(p);
            p += tex_pixels(w, h, levels);
            break;
        }
        case VC_DRAW: {
            ++p;
            const uint8_t fl = rd<uint8_t>(p);
            const uint32_t pieces = rd<uint32_t>(p);
            const uint8_t* first = p;
            bool fits = !(fl & (VTX_NBT | VTX_SMALL));
            for (int go = 0; go < 2; ++go) {                     // looked at, then written
                p = first;
                if (go && fits) { out.insert(out.end(), at, first); out[out.size() - 5] = (uint8_t)(fl | VTX_SMALL); }
                for (uint32_t i = 0; i < pieces; ++i) {
                    const uint8_t* n_at = p;
                    uint32_t n = rd<uint32_t>(p);
                    if (go && fits) out.insert(out.end(), n_at, p);
                    for (uint32_t k = 0; k < n; ++k, p += vtx_bytes(fl)) {
                        if (!fits) continue;
                        GVtx g, back;
                        SVtx s;
                        std::memcpy(&g, p, sizeof g);
                        std::memcpy(s.pos, g.pos, sizeof s.pos); std::memcpy(s.mtx, g.mtx, sizeof s.mtx); std::memcpy(s.col, g.col, sizeof s.col);
                        std::memcpy(s.nrm, g.nrm, sizeof s.nrm); std::memcpy(s.tc, g.tc, sizeof s.tc);
                        vtx_widen(&s, back);
                        if (std::memcmp(&back, &g, sizeof g)) fits = false;
                        else if (go) out.insert(out.end(), (const uint8_t*)&s, (const uint8_t*)&s + sizeof s);
                    }
                }
            }
            if (fits) { ++narrow_yes; continue; }
            ++narrow_no;
            break;
        }
        default: rt_die("video: a capture's record has the byte %02X", *at);
        }
        copy(at);
    }
    return out;
}

uint64_t read_sum(const void* p, size_t n, uint64_t h) {
    h ^= 0xCBF29CE484222325ull;
    for (size_t i = 0; i < n; ++i) h = (h ^ ((const uint8_t*)p)[i]) * 0x100000001B3ull;
    return h;
}

void replay(const char* file) {
    replaying = true;
    // WIIKIT_REPLAY_READ=1: what the game's processor would read, the EFB
    // and its depth, before each copy (most clear it), as sums
    if (std::getenv("WIIKIT_REPLAY_READ")) replay_read = [] {
        std::vector<uint32_t> argb, z;
        rb_argb = &argb; rb_z = &z;
        efb_readback();
        auto [lo, hi] = std::minmax_element(z.begin(), z.end());
        rt_log("video: read back: colour %016llX, depth %016llX (%06X..%06X)", (unsigned long long)read_sum(argb.data(), argb.size() * 4, 0),
               (unsigned long long)read_sum(z.data(), z.size() * 4, 0), *lo, *hi);
    };
    replay_out = std::getenv("WIIKIT_REPLAY_OUT") ? std::getenv("WIIKIT_REPLAY_OUT") : "";
    FILE* f = std::fopen(file, "rb");
    if (!f) rt_die("video: no %s", file);
    auto get = [&](void* p, size_t n) { if (std::fread(p, 1, n, f) != n) rt_die("video: %s ends too early", file); };
    auto image = [&](Tex& t, uint32_t w, uint32_t h, uint32_t levels) {
        if (!w || !h || w > 8192 || h > 8192 || !levels || levels > 14) rt_die("video: %s: a texture of %u x %u", file, w, h);
        ensure_tex(t, (int)w, (int)h, (int)levels);
        for (uint32_t l = 0; l < levels; ++l) {
            int lw = std::max(1, (int)w >> l), lh = std::max(1, (int)h >> l);
            std::vector<uint8_t> px((size_t)lw * lh * 4);
            get(px.data(), px.size());
            glTextureSubImage2D(t.name, (GLint)l, 0, 0, lw, lh, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
        }
    };
    double ms = 0;
    const bool narrow = std::getenv("WIIKIT_REPLAY_SMALL") != nullptr;
    // WIIKIT_REPLAY_LOOPS=N: the whole file N times (to find what only a longer run shows)
    int loops = std::getenv("WIIKIT_REPLAY_LOOPS") ? std::max(1, std::atoi(std::getenv("WIIKIT_REPLAY_LOOPS"))) : 1;
    // WIIKIT_REPLAY_TIME=N: no pictures; the frames once, then N times without a pause: how fast the graphics chip is
    const int timed = std::getenv("WIIKIT_REPLAY_TIME") ? std::max(1, std::atoi(std::getenv("WIIKIT_REPLAY_TIME"))) : 0;
    std::vector<std::pair<uint8_t, Bytes>> kept;
    std::unique_ptr<GxState> start;
    int start_scale = 1;
    if (timed) replay_out.clear();
    for (int kind;;) {
        if ((kind = std::fgetc(f)) == EOF) {
            if (timed) {
                const int once = replay_n;
                glFinish();
                double cpu = 0;
                auto t0 = Clock::now();
                for (int i = 0; i < timed; ++i) {
                    set_scale(start_scale);
                    state_load(*start);
                    auto c0 = Clock::now();
                    for (auto& [scene, data] : kept) { chunk_scene = scene; chunk_at = Clock::now(); exec(data); }
                    cpu += std::chrono::duration<double, std::milli>(Clock::now() - c0).count();
                    if (i % 4 == 3) gpu_collect();
                }
                glFinish();
                double all = std::chrono::duration<double, std::milli>(Clock::now() - t0).count(), n = (double)(replay_n - once);
                rt_log("video: timed: %.0f frames at x%g, %.2f ms a frame; the renderer's thread %.2f ms", n, Q / 4.0, all / n, cpu / n);
            }
            if (--loops <= 0) break;
            std::fseek(f, 0, SEEK_SET);
            replay_n = 0;
            if (loops % 10 == 0) gpu_collect();
            continue;
        }
        uint32_t v[4];
        if (kind == 'S') {
            get(v, 4);
            auto s = std::make_unique<GxState>();
            get(s.get(), sizeof *s);
            // WIIKIT_REPLAY_SCALE=N: at another resolution (what it starts from is stretched)
            static const char* rs = std::getenv("WIIKIT_REPLAY_SCALE");
            start_scale = rs ? std::max(4, quarters(std::atof(rs))) : std::clamp(v[0] >= 0x100 ? (int)v[0] - 0x100 : (int)v[0] * 4, 4, 24);
            set_scale(start_scale);
            play_scale = Q;
            state_load(*s);
            if (timed) start = std::move(s);
        } else if (kind == 'T') {
            get(v, 16);
            image(texs[v[0]], v[1], v[2], v[3]);
        } else if (kind == 'E') {
            get(v, 16);
            Tex& t = efb_copies[v[0]];
            image(t, v[1], v[2], 1);
            t.scale = v[3] >= 0x100 ? (int)v[3] - 0x100 : (int)v[3] * 4;
        } else if (kind == 'C') {
            uint8_t scene;
            get(&scene, 1);
            get(v, 4);
            std::vector<uint8_t> all(v[0]);
            get(all.data(), all.size());
            if (narrow) all = narrowed(all);
            Bytes data = std::make_shared<Record>(record_placed(all.data(), all.data() + all.size()));
            chunk_scene = scene;
            chunk_at = Clock::now();
            if (timed) kept.emplace_back(scene, data);
            exec(data);
            ms += std::chrono::duration<double, std::milli>(Clock::now() - chunk_at).count();
        } else rt_die("video: %s: an unknown part %02X", file, kind);
    }
    std::fclose(f);
    if (replay_read) {                             // and every copy the game may read
        std::vector<uint8_t> copy;
        rb_rgba = &copy;
        rb_w = EFB_W; rb_h = EFB_H;
        uint64_t h = 0;
        size_t n = 0;
        for (auto& [addr, t] : efb_copies) if (t.name) { copy_readback(addr); h = read_sum(copy.data(), copy.size(), h); ++n; }
        rt_log("video: read back: %zu copies %016llX", n, (unsigned long long)h);
    }
    if (narrow) rt_log("video: draws made small: %llu; left: %llu", (unsigned long long)narrow_yes, (unsigned long long)narrow_no);
    GLenum e = glGetError();
    if (g_vk && g_vperf_on) { vkgl_report(1, vk_try); rt_note("vulkan: copies nobody reads, left out: %d", (int)vk_unread); }
    rt_log("video: replayed %d frames, %llu draws (%.0f ms, pictures written included); in-betweens %d; draws that need a second blend colour: %llu, a logic operation: %llu; driver errors: %llu, last %04X",
           replay_n, (unsigned long long)cnt.draws, ms, ibs.skips[ib::DRAWN], (unsigned long long)cnt.two_alphas, (unsigned long long)cnt.logic, (unsigned long long)gl_errors, e);
    if (g_vk) { gl_errors += vkgl_faults(); vkgl_save(); rt_log("video: Vulkan: %d pipelines made while a draw waited; faults %llu", vkgl_made(true), (unsigned long long)vkgl_faults()); }
    std::fflush(stdout);
    std::_Exit(e || gl_errors ? 1 : 0);
}

}  // namespace

// ---- the vertices' blocks, and the record as one piece -----------------------------------------------
VtxBlock g_vtx[VTX_BLOCKS];
// Beside the game's start: some blocks made ahead and touched once. A new place's first frame needs up to 90 MB for its
// textures, and memory fresh from the system costs more there than the work itself.
constexpr int BLOCKS_AHEAD = 36;
static void vtx_ahead() {
    for (int i = 0; i < BLOCKS_AHEAD; ++i) {
        VtxBlock* b;
        { std::lock_guard<std::mutex> lk(vtx_mx); if (vtx_made == VTX_BLOCKS) return; b = &g_vtx[vtx_made]; b->id = vtx_made++; }
        b->size = VTX_BLOCK;
        vkgl_block(*b);
        std::memset(b->p, 0, b->size);
        std::lock_guard<std::mutex> lk(vtx_mx);
        vtx_free.push_back(b);
    }
}
size_t tex_pixels(int w, int h, int levels) {
    size_t n = 0;
    const bool packed = levels & TEX_PACKED;
    levels &= ~TEX_PACKED;
    for (int l = 0; l < levels; ++l) n += packed ? gxtex_bc1_size(std::max(1, w >> l), std::max(1, h >> l)) : (size_t)std::max(1, w >> l) * (size_t)std::max(1, h >> l) * 4;
    return n;
}
VtxBlock* vtx_take(uint32_t least) {
    std::unique_lock<std::mutex> lk(vtx_mx);
    vtx_cv.wait(lk, [] { return vtx_ready; });
    for (size_t i = 0; i < vtx_free.size(); ++i) {
        VtxBlock* b = vtx_free[i];
        if (b->size < least || (g_vk && b->tag > vkgl_done())) continue;
        vtx_free.erase(vtx_free.begin() + (ptrdiff_t)i);
        b->refs = 1;
        return b;
    }
    if (vtx_made == VTX_BLOCKS) rt_die("video: no more blocks for vertices");
    VtxBlock* b = &g_vtx[vtx_made];
    b->id = vtx_made++;
    b->size = std::max(least, VTX_BLOCK);
    if (g_vk) vkgl_block(*b);
    else b->p = static_cast<uint8_t*>(std::malloc(b->size));
    if (!b->p) rt_die("video: no memory for vertices");
    b->refs = 1;
    return b;
}
void vtx_drop(VtxBlock* b) {
    if (--b->refs) return;
    if (g_vk) b->tag = vkgl_now();                     // the chip may still read it: free when this submission is done
    std::lock_guard<std::mutex> lk(vtx_mx);
    vtx_free.push_back(b);
}

// Goes over a record's commands; draw(first byte, flags, pieces, at the pieces' part) gives where the next command begins,
// tex(first byte, after its head, bytes of pixels) too.
template <class Draw, class TexUp> static void record_walk(const uint8_t* p, const uint8_t* end, std::vector<uint8_t>& out, Draw draw, TexUp tex) {
    auto u16 = [](const uint8_t* q) { uint16_t v; std::memcpy(&v, q, 2); return (size_t)v; };
    while (p < end) {
        const uint8_t* at = p;
        switch (*p++) {
        case VC_BP: p += 4; break;
        case VC_XF: p += 4 + 4 * u16(p + 2); break;
        case VC_TEXBIND: case VC_TEXEFB: p += 5; break;
        case VC_FRAME: case VC_DRAWDONE: break;
        case VC_TEXDROP: p += 4; break;
        case VC_TEXUP: p = tex(at, at + TEX_HEAD, tex_pixels((int)u16(p + 5), (int)u16(p + 7), p[9])); continue;
        case VC_DRAW: {
            uint32_t pieces;
            std::memcpy(&pieces, at + 3, 4);
            p = draw(at, at[2], pieces, at + 7);
            continue;
        }
        default: rt_die("video: a record has the byte %02X", *at);
        }
        out.insert(out.end(), at, p);
    }
}
std::vector<uint8_t> record_inline(const uint8_t* p, const uint8_t* end) {
    std::vector<uint8_t> out;
    record_walk(p, end, out, [&](const uint8_t* at, uint8_t flags, uint32_t pieces, const uint8_t* q) {
        uint32_t w[2];
        std::memcpy(w, q, 8);
        q += 8;
        const uint8_t* v = g_vtx[w[0]].p + w[1];
        out.insert(out.end(), at, at + 7);
        for (uint32_t i = 0, n; i < pieces; ++i, q += 4) {
            std::memcpy(&n, q, 4);
            out.insert(out.end(), q, q + 4);
            out.insert(out.end(), v, v + n * vtx_bytes(flags));
            v += n * vtx_bytes(flags);
        }
        return q;
    }, [&](const uint8_t* at, const uint8_t* q, size_t bytes) {
        uint32_t w[2];
        std::memcpy(w, q, 8);
        const uint8_t* px = g_vtx[w[0]].p + w[1];
        out.insert(out.end(), at, q);
        out.insert(out.end(), px, px + bytes);
        return q + 8;
    });
    return out;
}
Record record_placed(const uint8_t* p, const uint8_t* end) {
    Record rec;
    std::vector<uint8_t> out;
    VtxBlock* b = nullptr;
    size_t used = 0;
    record_walk(p, end, out, [&](const uint8_t* at, uint8_t flags, uint32_t pieces, const uint8_t* q) {
        const size_t size = vtx_bytes(flags);
        const uint8_t* first = q;
        size_t bytes = 0;
        for (uint32_t i = 0, n; i < pieces; ++i, q += 4 + n * size) { std::memcpy(&n, q, 4); bytes += n * size; }
        used = (used + size - 1) / size * size;
        if (!b || used + bytes > b->size) { if (b) vtx_drop(b); b = vtx_take((uint32_t)std::max<size_t>(bytes, VTX_BLOCK)); used = 0; }
        rec.use(b);
        const uint32_t w[2] = {b->id, (uint32_t)used};
        out.insert(out.end(), at, at + 7);
        out.insert(out.end(), (const uint8_t*)w, (const uint8_t*)w + 8);
        for (uint32_t i = 0, n; i < pieces; ++i) {
            std::memcpy(&n, first, 4);
            out.insert(out.end(), first, first + 4);
            std::memcpy(b->p + used, first + 4, n * size);
            used += n * size;
            first += 4 + n * size;
        }
        return q;
    }, [&](const uint8_t* at, const uint8_t* q, size_t bytes) {
        used = (used + 63) / 64 * 64;
        if (!b || used + bytes > b->size) { if (b) vtx_drop(b); b = vtx_take((uint32_t)std::max<size_t>(bytes, VTX_BLOCK)); used = 0; }
        rec.use(b);
        const uint32_t w[2] = {b->id, (uint32_t)used};
        out.insert(out.end(), at, q);
        out.insert(out.end(), (const uint8_t*)w, (const uint8_t*)w + 8);
        std::memcpy(b->p + used, q, bytes);
        used += bytes;
        return q + bytes;
    });
    if (b) vtx_drop(b);
    rec.assign(out.begin(), out.end());
    return rec;
}

// ---- the game's side ------------------------------------------------------------------------------
bool video_enabled() { return opt.enabled; }
float gx_depth_far(uint32_t zmode) {
    static const int steps = std::getenv("WIIKIT_ZNEAR") ? std::clamp(std::atoi(std::getenv("WIIKIT_ZNEAR")), 0, 4096) : 4;
    return (zmode & 0x1F) == 0x07 ? 1 - (float)steps / 16777216.0f : 1.0f;             // tested, "not behind", not written
}
namespace {
struct Question { std::string title, text, yes, no; int answer = -1; };
std::mutex question_mx;
std::condition_variable question_cv;
Question* question = nullptr;
bool answer_question() {                                       // on the window's thread. true: to quit
    std::unique_lock<std::mutex> lk(question_mx);
    if (!question) return false;
    const SDL_MessageBoxButtonData buttons[] = {{SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 0, question->yes.c_str()}, {0, 1, question->no.c_str()}};
    const SDL_MessageBoxData box = {SDL_MESSAGEBOX_WARNING, win, question->title.c_str(), question->text.c_str(), 2, buttons, nullptr};
    int choice = 0;
    SDL_SetWindowRelativeMouseMode(win, false);
    rt_log("video: asked: %s", question->title.c_str());
    const bool shown = SDL_ShowMessageBox(&box, &choice);
    if (!shown) SDL_Delay(1000);                                // no box here: try again a little later
    const bool quit = shown && choice == 1;
    question->answer = quit ? 1 : 0;
    question = nullptr;
    question_cv.notify_all();
    return quit;
}
}  // namespace
bool video_below() { return below_there.load(std::memory_order_relaxed); }
#ifdef __ANDROID__
void video_below_window(ANativeWindow* w, int width, int height) {
    std::lock_guard<std::mutex> lk(below_mx);
    if (below_given.w) ANativeWindow_release(below_given.w);               // never taken up
    below_given = {w, width, height, true};
}
#endif
bool video_ask(const std::string& title, const std::string& text, const std::string& yes, const std::string& quit) {
    if (!video_enabled()) { std::this_thread::sleep_for(std::chrono::seconds(1)); return true; }
    Question q{title, text, yes, quit};
    hw_run_unlocked([&] {                                       // (else the window's thread, in the middle of a picture, may wait for the lock, and no box comes)
        std::unique_lock<std::mutex> lk(question_mx);
        question_cv.wait(lk, [] { return !question; });         // (another thread's question first)
        question = &q;
        question_cv.wait(lk, [&] { return q.answer >= 0; });
        lk.unlock();
        while (q.answer == 1) std::this_thread::sleep_for(std::chrono::seconds(1));      // the window's thread ends the program
    });
    return true;
}
void video_configure(const VideoOptions& o) { opt = o; Q = std::max(4, quarters(o.scale)); }
void video_set_scene(bool on) { scene_on = on; }


void video_gp_thread_begins() {
#ifdef __ANDROID__
    gp_tid = (int)gettid();
    pthread_setname_np(pthread_self(), "gp");
#endif
}

#ifdef __ANDROID__
// the core the game's thread is on, looked at ten times a second: a slow step may be one on a slower core
std::atomic<int> game_core[16]{};
static void game_where(int tid) {
    static int fd = -1, of = 0;
    if (tid != of) { if (fd >= 0) ::close(fd); fd = ::open(("/proc/self/task/" + std::to_string(tid) + "/stat").c_str(), O_RDONLY | O_CLOEXEC); of = tid; }
    char b[512];
    const ssize_t n = fd < 0 ? -1 : ::pread(fd, b, sizeof b - 1, 0);
    if (n <= 0) return;
    b[n] = 0;
    const char* p = std::strrchr(b, ')');              // its name may hold blanks; "processor" is the 39th, the one after the name the 3rd
    for (int k = 2; p && k < 39; ++k) p = std::strchr(p + 1, ' ');
    if (const int c = p ? std::atoi(p + 1) : -1; c >= 0 && c < 16) ++game_core[c];
}
#endif

bool video_submit(Record& rec, int frames, int wait_ms, const Clock::time_point* at) {
#ifdef __ANDROID__
    if (frames > 0) {
        // of a thread, whichever hands the frame over (its clock's number: Linux' own rule)
        auto spent = [](int tid, int& of, uint64_t& before) -> uint64_t {
            timespec t{};
            uint64_t now = 0;
            if (tid && !clock_gettime((clockid_t)((~(unsigned)tid << 3) | 6u), &t)) now = (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
            const uint64_t took = tid == of && before && now > before ? now - before : 0;      // (another thread after a quick load)
            of = tid;
            before = now;
            return took > 1000000 ? took : 0;                  // (tried again while the renderer is behind: nothing in it)
        };
        static uint64_t of_game = 0, of_gp = 0;
        static int game_was = 0, gp_was = 0;
        if (uint64_t took = spent(g_game_tid.load(), game_was, of_game)) {
            game_ns += took;
            ++game_n;
            if (took > game_most) game_most = took;
            game_usual = game_usual + ((float)std::min(took / 1e6, 60.0) - game_usual) * 0.2f;
            hint_thread<2>((double)took / 1e6);
            if (g_vperf_on && game_n % 6 == 0) game_where(g_game_tid.load());
        }
        if (gp_tid)
            if (uint64_t took = spent(gp_tid.load(), gp_was, of_gp)) {
                gp_ns += took;
                ++gp_n;
                if (took > gp_most) gp_most = took;
                hint_thread<4>((double)took / 1e6);
            }
    }
#endif
    auto t0 = Clock::now();
    std::unique_lock<std::mutex> lk(qmx);
    // frames in flight: each one queued is 33 ms more between what the game
    // decides and what is seen, and one less the game and the renderer can
    // work on side by side
    auto room = [] { return q_frames < opt.frames_ahead && q.size() < 256; };
    bool ok = true;
    if (wait_ms < 0) q_space.wait(lk, room);
    else ok = q_space.wait_for(lk, std::chrono::milliseconds(wait_ms), room);
    if (g_vperf_on) g_vperf.wait += (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t0).count();
    if (!ok) return false;
    q.push_back(Chunk{std::move(rec), frames, false, 0, at ? *at : Clock::now(), scene_on.load()});
    q_frames += frames;
    // a buffer the renderer is done with, capacity and pages kept: fresh
    // allocations of megabytes a frame cost page faults and copies as they grow
    if (!spare.empty()) {
        rec = std::move(spare.back());
        spare.pop_back();
    } else {
        rec = Record();
        rec.reserve(2u << 20);
    }
    lk.unlock();
    if (wake) SDL_SignalSemaphore(wake);
    return true;
}

bool video_efb_read(std::vector<uint32_t>& argb, std::vector<uint32_t>& z) {
    if (!opt.enabled) return false;
    std::unique_lock<std::mutex> lk(rb_mx);
    rb_argb = &argb;
    rb_z = &z;
    rb_ready = false;
    {
        std::lock_guard<std::mutex> ql(qmx);
        q.push_back(Chunk{{}, 0, true});
    }
    if (wake) SDL_SignalSemaphore(wake);
    // the console's CPU takes its interrupts while it waits: so does this wait
    while (!rb_ready) {
        rb_cv.wait_for(lk, std::chrono::milliseconds(1));
        if (!rb_ready && t_ppc && g_ppc_pending.load(std::memory_order_relaxed)) {
            lk.unlock();
            ppc_poll(*t_ppc);
            lk.lock();
        }
    }
    return true;
}

bool video_copies_ask(const std::shared_ptr<VideoCopies>& c) {
    if (!opt.enabled) return false;
    if (c->all.empty()) { c->ready = true; return true; }
    {
        std::lock_guard<std::mutex> ql(qmx);
        q.push_back(Chunk{{}, 0, true, 0});
        q.back().copies = c;
    }
    if (wake) SDL_SignalSemaphore(wake);
    return true;
}
void video_copies_wait(VideoCopies& c, bool game) {
    std::unique_lock<std::mutex> lk(c.mx);
    while (!c.ready) {
        c.cv.wait_for(lk, std::chrono::milliseconds(game ? 1 : 50));
        if (game && !c.ready && t_ppc && g_ppc_pending.load(std::memory_order_relaxed)) {
            lk.unlock();
            ppc_poll(*t_ppc);
            lk.lock();
        }
    }
}
bool video_copy_read(uint32_t addr, int w, int h, std::vector<uint8_t>& rgba) {
    if (!opt.enabled) return false;
    std::unique_lock<std::mutex> lk(rb_mx);
    rb_rgba = &rgba;
    rb_w = w;
    rb_h = h;
    rb_ready = false;
    {
        std::lock_guard<std::mutex> ql(qmx);
        q.push_back(Chunk{{}, 0, true, addr});
    }
    if (wake) SDL_SignalSemaphore(wake);
    while (!rb_ready) {                              // taking interrupts meanwhile, as video_efb_read
        rb_cv.wait_for(lk, std::chrono::milliseconds(1));
        if (!rb_ready && t_ppc && g_ppc_pending.load(std::memory_order_relaxed)) {
            lk.unlock();
            ppc_poll(*t_ppc);
            lk.lock();
        }
    }
    return true;
}

namespace {
std::atomic<float>& wide_now() {
    static std::atomic<float> w = [] { const char* e = std::getenv("WIIKIT_WIDE"); float a = 0, b = 1; return e && std::sscanf(e, "%f:%f", &a, &b) >= 1 && b > 0 ? a / b : 0.0f; }();
    return w;
}
}
float video_wide() { return wide_now().load(std::memory_order_relaxed); }
void video_set_wide(float w) { wide_now() = w; }
void video_light_view(float x, float y) {
    uint32_t a, b; std::memcpy(&a, &x, 4); std::memcpy(&b, &y, 4); const uint64_t v = (uint64_t)b << 32 | a; const uint32_t n = light_views.load(std::memory_order_relaxed);
    if (light_view[(n + 7) % 8].load(std::memory_order_relaxed) != v) light_view[n % 8].store(v, std::memory_order_relaxed), light_views.store(n + 1, std::memory_order_relaxed);
}
void video_shots(const std::string& dir) { shot_dir = dir; }
void video_set_xfb(uint32_t a) { xfb_addr.store(a); }
void video_set_lines(uint32_t n) { vi_lines.store(n); }
std::atomic<bool> want_relative{false};
std::mutex motion_mx;
float motion_x = 0, motion_y = 0;
void video_set_relative_mouse(bool on) { want_relative = on; }
void video_take_mouse_motion(float& dx, float& dy) {
    std::lock_guard<std::mutex> lk(motion_mx);
    dx = motion_x; dy = motion_y;
    motion_x = motion_y = 0;
}

PadState video_pad() {
    std::lock_guard<std::mutex> lk(pad_mx);
    return pad;
}
uint32_t video_prompts() {
    const uint64_t now = prompt_frame, seek = prompt_seek, act = prompt_act;
    return (seek && now <= seek + 4 ? 256u : 0u) | (act && now <= act / 32 + 4 ? (uint32_t)(act % 32) : 0u);
}
bool video_touched() { return touch_there.load(std::memory_order_relaxed); }
void video_touch(bool on, uint32_t buttons, float lx, float ly, float rx, float ry) {
    ClassicState s;
    s.connected = on;
    for (size_t i = 0; on && i < std::size(GAME_NAMES); ++i) if (buttons >> i & 1) s.buttons |= GAME_NAMES[i].bit;
    s.lt = s.buttons & CL_L ? 1.0f : 0.0f;
    s.rt = s.buttons & CL_R ? 1.0f : 0.0f;
    if (on) { s.lx = std::clamp(lx, -1.0f, 1.0f); s.ly = std::clamp(ly, -1.0f, 1.0f); s.rx = std::clamp(rx, -1.0f, 1.0f); s.ry = std::clamp(ry, -1.0f, 1.0f); }
    touch_there = on || prompt_tell;
    std::lock_guard<std::mutex> lk(touch_mx);
    touch_taps.change(s.buttons);
    touch_now = s;
    if (!on) touch_taps.clear();
}
ClassicState video_classic(int chan) {
    std::lock_guard<std::mutex> lk(pad_mx);
    return chan >= 0 && chan < 4 ? classic[chan] : ClassicState{};
}
ClassicState video_classic_look(int chan) {
    ClassicState k = video_classic(chan);
    if (chan != 0) return k;
    {
        std::lock_guard<std::mutex> lk(touch_mx);
        const uint32_t held = touch_taps.look(std::chrono::duration<double>(Clock::now().time_since_epoch()).count());
        k.buttons |= held;
        if (held & CL_L) k.lt = 1;
        if (held & CL_R) k.rt = 1;
    }
    static const bool tell = std::getenv("WIIKIT_PADLOG") != nullptr;
    if (static uint32_t was = 0; tell && k.buttons != was) {              // what the game itself sees, look by look
        std::string s;
        for (auto& n : GAME_NAMES) if (k.buttons & n.bit) { s += ' '; s += n.name; }
        rt_log("padseen:%s", s.empty() ? " nothing" : s.c_str());
        was = k.buttons;
    }
    return k;
}
void video_set_rumble(int chan, bool on) {
    if (chan >= 0 && chan < 4) rumble_want[chan] = on;
}
void video_sixty(bool on) { sixty_on.store(on, std::memory_order_relaxed); slow_rate(on ? 60 : 30); }
void video_retrace() {
    retrace_at.store(Clock::now().time_since_epoch().count(), std::memory_order_relaxed);
    retraces.fetch_add(1);
    if (wake) SDL_SignalSemaphore(wake);
}

// ---- the window --------------------------------------------------------------------------------
namespace {
// The port's menu, in place of the Wii's Home Button menu: Esc, or the
// phone's Back. True: quit.
bool (*own_menu)() = nullptr;                          // a port's own, in place of the box below
bool pause_menu(const char* title) {
    if (own_menu) {
        SDL_SetWindowRelativeMouseMode(win, false);
        os_pause(true);
        slow_pictures_rest(800);
        const bool quit = own_menu();
        if (!quit) os_pause(false);
        return quit;
    }
    const SDL_MessageBoxButtonData buttons[] = {
        {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT | SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 0, "Resume"},
        {0, 1, "Quit"}};
    SDL_MessageBoxData box = {SDL_MESSAGEBOX_INFORMATION, win, title, "Paused. What was not saved in the game is lost if you quit.",
                              2, buttons, nullptr};
    int choice = 0;
    SDL_SetWindowRelativeMouseMode(win, false);
    os_pause(true);
    const bool quit = SDL_ShowMessageBox(&box, &choice) && choice == 1;
    if (!quit) os_pause(false);
    return quit;
}

// The phone: asleep, or another app in front. SDL tells it from within
// SDL_PollEvent and then holds this thread there until the game is back.
void vk_well();
void driver_well();
bool SDLCALL on_app_event(void*, SDL_Event* e) {
    if (e->type == SDL_EVENT_WILL_ENTER_BACKGROUND) { os_pause(true); slow_pictures_rest(500); vk_well(); driver_well(); warm_hold = true; if (g_vk) { vkgl_hold(true); vkgl_sleep(); } }
    if (e->type == SDL_EVENT_DID_ENTER_FOREGROUND) { os_pause(false); warm_hold = false; if (g_vk) { vkgl_wake(); vkgl_hold(false); } }
    return true;
}

// A start leaves a mark, taken away once pictures have been shown or the game was left, that counts the starts in a row
// that did not get there. The next start is one with Vulkan like any other (it may only have been closed at once). After
// two of them what a driver could trip over each time, its own cache on the disk, is made anew.
std::string vk_mark;
void (*fell)(const std::string& why) = nullptr;
void (*driver_off)(const std::string& why) = nullptr;
// The port's mark for a start with a driver of the player's own (WIIKIT_DRIVER_MARK): it goes after half a minute of pictures,
// or when the game is left in order. Still there at the next start, that driver ended or stopped the game.
void driver_well() {
    static std::string mark = [] { const char* e = std::getenv("WIIKIT_DRIVER_MARK"); return std::string(e ? e : ""); }();
    if (mark.empty() || cnt.presents < 60) return;
    std::error_code ec;
    std::filesystem::remove(mark, ec);
    mark.clear();
}
void vk_begin() {
    if (opt.shader_cache.empty()) return;
    vk_mark = opt.shader_cache + "/vulkan-starting.txt";
    int before = 0;
    if (FILE* f = std::fopen(vk_mark.c_str(), "rb")) { if (std::fscanf(f, "%d", &before) != 1) before = 1; std::fclose(f); }
    std::error_code ec;
    if (before) rt_log("video: starts before this one that ended before the game was seen: %d", before);
    if (before >= 2)
        for (std::filesystem::directory_iterator i(opt.shader_cache + "/vulkan", ec), end; !ec && i != end; i.increment(ec))
            if (i->path().filename().string().rfind("driver-", 0) == 0) { std::error_code e2; std::filesystem::remove(i->path(), e2); rt_log("video: the driver's cache is made anew"); }
    std::filesystem::create_directories(opt.shader_cache, ec);
    if (FILE* f = std::fopen(vk_mark.c_str(), "wb")) { std::fprintf(f, "%d\n", before + 1); std::fclose(f); }
}
void vk_well() {
    if (vk_mark.empty()) return;
    std::error_code ec;
    std::filesystem::remove(vk_mark, ec);
    vk_mark.clear();
}

// The console's compressed textures kept so (CMPR as BC1): an eighth of the memory, and less to read for the chip. The option
// packed-textures, or WIIKIT_PACKED=1. Vulkan, and a chip that knows BC1; not while frames are captured.
bool packed_can = false;
void packed_begin() {
    packed_can = g_vk && vkgl_bc1() && !std::getenv("WIIKIT_CAPTURE");
    const char* e = std::getenv("WIIKIT_PACKED");
    if (e && e[0] == '1') { g_tex_packed = packed_can; rt_log("video: compressed textures wanted: %s", packed_can ? "yes" : "the chip cannot"); }
}

// Options changed while the game runs, by a port's menu; taken by the
// renderer's thread before it goes on. Names and values as in the settings.
std::mutex options_mx;
std::vector<std::pair<std::string, std::string>> options_new;
void take_options() {
    std::vector<std::pair<std::string, std::string>> now;
    {
        std::lock_guard<std::mutex> lk(options_mx);
        now.swap(options_new);
    }
    for (auto& [name, v] : now) {
        const bool yes = v == "yes";
        const bool known =
            name == "face-buttons" ? (face_by_place = v == "position", true) :
            name == "buttons" ? set_pad_map(v) :
            name == "even-motion" ? (ib_hold = yes, true) :
            name == "in-between" ? (ib_want = yes, true) :
            name == "packed-textures" ? (g_tex_packed = yes && packed_can, true) :
            name == "bottom-screen" ? (below_want = v == "yes", true) :
            name == "small-effects" ? (small_fx_want = std::atoi(v.c_str()), true) :
            name == "between-reuse" ? (ib_reuse_want = std::atoi(v.c_str()), true) :
            name == "resolution" && std::atof(v.c_str()) >= 1 ? (play_scale = std::min(quarters(std::atof(v.c_str())), 16), true) :   // from the next frame on
            name == "cutscene-resolution" ? (scene_scale = std::min(quarters(std::atof(v.c_str())), 16), true) :
            name == "heavy-960" ? (ease_on = yes, true) :
            name == "cutscenes-60" ? (opt.inbetween_scenes = yes, true) :
            name == "slowdown-recorder" ? (slow_enable(yes), g_vperf_on = perf_asked || g_slow_on, true) :
            video_game_option && video_game_option(name, v);
        rt_log("option: %s = %s%s", name.c_str(), v.c_str(), known ? "" : " (not while the game runs)");
    }
}
// WIIKIT_SET="40:face-buttons=position 50:...": options changed at these seconds (tests)
void set_test(double t) {
    static const char* s = script_text("WIIKIT_SET");
    double at;
    int n = 0;
    if (!s || !*s || std::sscanf(s, " %lf:%n", &at, &n) != 1 || !n || t < at) return;
    const char* e = s + n;
    const char* end = std::strchr(e, ' ');
    const std::string one = end ? std::string(e, end) : std::string(e);
    s = end ? end : e + one.size();
    if (one.rfind("report=", 0) == 0) video_report(one.substr(7));
    else if (one.rfind("press=", 0) == 0) { if (pad_action) pad_action(one.substr(6)); }
    else if (one.rfind("dff=", 0) == 0) gx_dff(one.substr(4));
    else if (one.rfind("save=", 0) == 0) snap_save(one.substr(5), "test");
    else if (one.rfind("load=", 0) == 0) snap_load(one.substr(5), "", "");
    else if (one.rfind("loadkeep=", 0) == 0) snap_load(one.substr(9), one.substr(9) + ".before", "before");
    else if (size_t q = one.find('='); q != std::string::npos) video_option(one.substr(0, q), one.substr(q + 1));
}

// WIIKIT_PAUSE=AT:LENGTH,...: pauses at these seconds of the game, for so
// many of the clock on the wall (the same as the phone's sleep, tested anywhere)
void pause_test(double t) {
    static const char* s = std::getenv("WIIKIT_PAUSE");
    double at, len;
    int n = 0;
    if (!s || !*s || std::sscanf(s, "%lf:%lf%n", &at, &len, &n) != 2 || t < at) return;
    s += n;
    if (*s == ',') ++s;
    os_pause(true);
    for (uint64_t end = SDL_GetTicks() + (uint64_t)(len * 1000); SDL_GetTicks() < end; SDL_Delay(10)) SDL_PumpEvents();
    os_pause(false);
}
}  // namespace

std::atomic<int> g_tex_packed{0};
bool (*video_game_option)(const std::string& name, const std::string& value) = nullptr;
void video_option(const std::string& name, const std::string& value) {
    std::lock_guard<std::mutex> lk(options_mx);
    options_new.emplace_back(name, value);
}
void video_set_menu(bool (*menu)()) { own_menu = menu; }
void video_set_actions(void (*pressed)(const std::string&)) { pad_action = pressed; }
void video_set_report(VideoPictureSink sink, void (*done)(const std::string&, int)) { report_sink = sink; report_done = done; }
bool video_write_picture(const std::string& path, int w, int h, const uint8_t* rgba) {
    if (report_sink) return report_sink(path, w, h, rgba);
    write_png(path + ".png", w, h, rgba);
    return true;
}
void video_picture(const std::string& dir) { std::lock_guard<std::mutex> lk(report_mx); picture_want = dir; }
bool video_report(const std::string& dir) {
    std::lock_guard<std::mutex> lk(report_mx);
    if (!keep_on || !report_want.empty()) return false;
    report_want = dir;
    return true;
}
namespace {
std::mutex place_mx;
std::string place_now, stats_now;
}
void video_set_place(const std::string& place) { { std::lock_guard<std::mutex> lk(place_mx); place_now = place; } slow_place(); }
std::string video_stats() { std::lock_guard<std::mutex> lk(place_mx); return stats_now; }
void video_set_fell(void (*told)(const std::string&)) { fell = told; }
void video_set_driver_off(void (*told)(const std::string&)) { driver_off = told; }
const char* video_renderer() { return g_vk ? "Vulkan" : "OpenGL"; }
std::string video_place() { std::lock_guard<std::mutex> lk(place_mx); return place_now; }

void video_run(const char* title) {
    // WIIKIT_VKPACK=FILE: no game, only the shaders of the lists translated for Vulkan into this file
    if (const char* e = std::getenv("WIIKIT_VKPACK")) {
        std::vector<std::string> lists = opt.shader_lists;
        if (const char* p = std::getenv("WIIKIT_PIPELINES")) lists.push_back(p);
        { std::string vs, fs; gx_shader_general(vs, fs); vkgl_general(vs, fs); }
        const bool ok = vkgl_pack(lists, e, list_source);
        std::fflush(stdout);
        std::_Exit(ok ? 0 : 1);
    }
#ifdef __ANDROID__
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");       // Back opens the menu
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
#endif
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) rt_die("video: SDL_Init: %s", SDL_GetError());
    bool debug = std::getenv("WIIKIT_GLDEBUG") != nullptr;
#ifndef __ANDROID__
    // WIIKIT_GLES=1: OpenGL ES 3.2, the phone's renderer up to version 0.3.0, where the driver has it (gles.cpp);
    // 31: on a 3.1 driver with extensions, to test on ANGLE, which is strict
    if (const char* es = std::getenv("WIIKIT_GLES")) { g_es = es[0] == '1' || es[0] == '3'; g_es31 = !std::strcmp(es, "31"); }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, g_es ? 3 : 4);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, g_es ? 2 : 5);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, g_es ? SDL_GL_CONTEXT_PROFILE_ES : SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    if (debug) SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_DEBUG_FLAG);
#endif
    // 720 lines at the screen's shape unless --window says otherwise;
    // fullscreen is SDL's borderless one at the desktop's mode: the other
    // windows stay, and the picture keeps its shape with bars at the sides
    int w0 = opt.window_w ? opt.window_w : (int)std::lround(720 * screen_aspect()), h0 = opt.window_h ? opt.window_h : 720;
    SDL_WindowFlags wflags = SDL_WINDOW_RESIZABLE;
    if (opt.fullscreen) wflags |= SDL_WINDOW_FULLSCREEN;
    // The renderer on Vulkan 1.3: always on Android; on a PC with WIIKIT_VULKAN=1, else OpenGL draws (the reference for pictures).
    // A start that does not succeed is tried again, five times in all; then the port is told (video_set_fell) and the game ends.
#ifdef __ANDROID__
    const bool vk = true;
#else
    const char* asked = std::getenv("WIIKIT_VULKAN");
    const bool vk = asked && *asked == '1';
#endif
    if (vk) {
        vk_begin();
        const char* bad = std::getenv("WIIKIT_VKTEST");         // open:N: the first N tries fail; crash: it ends the game after some pictures (tests)
        const int fail = bad && !std::strncmp(bad, "open:", 5) ? std::atoi(bad + 5) : 0;         // window:N: Vulkan is there, the window is not
        const int blind = bad && !std::strncmp(bad, "window:", 7) ? std::atoi(bad + 7) : 0;
        std::string why;
        for (int n = 1; n <= 5 && !g_vk; ++n) {
            if (n > 1) SDL_Delay(400);
            if (n <= fail) why = "a test wants it so";
            else if (vkgl_open(debug, why)) {
                win = SDL_CreateWindow(title, w0, h0, wflags | SDL_WINDOW_VULKAN);
                if (!win) why = SDL_GetError();
                else if (n > blind ? vkgl_window(win, why) : (why = "a test wants no window", false)) { g_vk = true; g_es = false; }
                else { SDL_DestroyWindow(win); win = nullptr; }
            }
            if (!g_vk) rt_log("video: Vulkan did not start, try %d of 5: %s", n, why.c_str());
            else if (n > 1) rt_log("video: Vulkan started at try %d", n);
        }
        if (!g_vk) {
            if (fell) { fell(why); SDL_Delay(8000); }            // time to read it
            rt_die("video: no Vulkan: %s", why.c_str());
        }
        if (driver_off && !vkgl_driver_fault().empty()) driver_off(vkgl_driver_fault());
    }
    if (!g_vk) win = SDL_CreateWindow(title, w0, h0, wflags | SDL_WINDOW_OPENGL);
    if (!win) rt_die("video: SDL_CreateWindow: %s", SDL_GetError());
    if (g_vk) vkgl_load();
#ifndef __ANDROID__
    else {
    SDL_GLContext ctx = SDL_GL_CreateContext(win);
    const std::string why = ctx ? "" : SDL_GetError();
    for (int minor = 1; g_es && !ctx && minor >= 0; --minor) {   // a driver may refuse the number and give its newest for a lower one
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, minor);
        ctx = SDL_GL_CreateContext(win);
    }
    if (!ctx) rt_die("video: no OpenGL %s context: %s", g_es ? "ES 3.2" : "4.5", why.c_str());
    SDL_GL_MakeCurrent(win, ctx);
    if (g_es) {
        auto name = reinterpret_cast<PFNGLGETSTRINGPROC>(SDL_GL_GetProcAddress("glGetString"));
        const char* has = name ? (const char*)name(GL_VERSION) : nullptr;
        const char* gpu = name ? (const char*)name(GL_RENDERER) : nullptr;
        int major = 0, minor = 0;
        if (!has || std::sscanf(has, "OpenGL ES %d.%d", &major, &minor) != 2 || major * 10 + minor < (g_es31 ? 31 : 32))
            rt_die("video: the game needs OpenGL ES 3.2; this graphics driver has \"%s\" (%s)", has ? has : "none", gpu ? gpu : "?");
    }
    SDL_GL_SetSwapInterval(0);                   // VI paces the presents
    if (!gl_load()) rt_die("video: OpenGL functions missing");
    rt_log("video: %s, %s", (const char*)glGetString(GL_RENDERER), (const char*)glGetString(GL_VERSION));
    if (debug) {
        glEnable(GL_DEBUG_OUTPUT);              // on by itself only in a debug context
        glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
        glDebugMessageCallback(gl_debug, nullptr);
    }
    }
#endif
    if (g_vk) rt_log("video: %s", vkgl_name());
    wake = SDL_CreateSemaphore(0);
    load_keys(opt.keys.empty() ? std::string("keys.txt") : opt.keys);
    if (opt.scale <= 0) {
        // enough EFB lines for the screen's height at the window's first
        // size: 3 for 1080 or 1440 lines, 2 for 720
        int ww = 0, wh = 0;
        SDL_GetWindowSizeInPixels(win, &ww, &wh);
        float aspect = screen_aspect();
        float sh = std::min((float)wh, (float)ww / aspect);
        Q = 4 * std::clamp((int)std::ceil(sh / 480 - 0.01f), 1, 4);
    }
    play_scale = Q;
    if (const char* e = std::getenv("WIIKIT_SCENESCALE")) opt.scene_scale = std::atof(e);
    scene_scale = quarters(opt.scene_scale);
    rt_log("video: internal resolution x%g (EFB %d x %d)", Q / 4.0, px(EFB_W), px(EFB_H));
    if (scene_scale) rt_log("video: in cutscenes x%g", scene_scale / 4.0);
    setup();
    { std::lock_guard<std::mutex> lk(vtx_mx); vtx_ready = true; }
    if (g_vk) std::thread(vtx_ahead).detach();
    vtx_cv.notify_all();
    warm_start();
    if (const char* e = std::getenv("WIIKIT_INBETWEEN")) opt.inbetween = std::atoi(e) != 0;
    if (const char* e = std::getenv("WIIKIT_IBSCENES")) opt.inbetween_scenes = std::atoi(e) != 0;
    ib_want = opt.inbetween;
    if (g_vk) vk_try_turn(0);
    packed_begin();
    if (const char* e = std::getenv("WIIKIT_HDTEX"); e && *e) {
        if (g_vk && vkgl_bc1()) hdtex_begin(e);
        else rt_log("hd textures: %s", g_vk ? "this graphics chip does not read their format" : "only with Vulkan");
    }
    if (const char* e = std::getenv("WIIKIT_REPLAY")) replay(e);

    g_vperf_on = perf_asked || g_slow_on;
    auto t0 = Clock::now(), t_title = t0;
    uint64_t frames_then = 0;
    uint32_t seen = retraces.load();
    std::string base_title = title;
    SDL_AddEventWatch(on_app_event, nullptr);
    for (;;) {
        SDL_Event e;
        bool quit = false;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_EVENT_QUIT) quit = true;
#ifndef __ANDROID__
            if (e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && below_win && e.window.windowID == SDL_GetWindowID(below_win)) below_want = false;
#endif
            if (e.type == SDL_EVENT_GAMEPAD_ADDED) pad_added(e.gdevice.which);
            if (e.type == SDL_EVENT_GAMEPAD_REMOVED) pad_removed(e.gdevice.which);
            // F11 or Alt+Enter: fullscreen and back
            if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat &&
                (e.key.scancode == SDL_SCANCODE_F11 ||
                 ((e.key.scancode == SDL_SCANCODE_RETURN || e.key.scancode == SDL_SCANCODE_KP_ENTER) &&
                  (e.key.mod & SDL_KMOD_ALT))))
                SDL_SetWindowFullscreen(win, !(SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN));
            // F10: in-between frames on and off
            if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_F10 && !e.key.repeat) ib_want = !ib_want;
            // F12: the next frame's GX commands to a file (debugging, as WIIKIT_GXTRACE)
            if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_F12 && !e.key.repeat)
                gx_trace_next_frame();
            if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat &&
                (e.key.scancode == SDL_SCANCODE_ESCAPE || e.key.scancode == SDL_SCANCODE_AC_BACK))
                quit |= pause_menu(base_title.c_str());
            if (e.type == SDL_EVENT_RENDER_DEVICE_RESET && !g_vk)      // (SDL also says so when it finds no OpenGL context to restore: with Vulkan there is none)
                rt_die("the graphics memory was lost while the game was in the background; please start it again");
        }
        // Android asleep, or another app in front: SDL has taken the context away, but lets this loop go round
        // once more before it holds the thread. What is drawn then is lost while gles.cpp takes it for done, and
        // the first draw after waking can crash the driver. So nothing is drawn until the context is back.
        if (!quit && !(g_vk ? vkgl_awake() : SDL_GL_GetCurrentContext() != nullptr)) {
            static uint64_t kept = 0;
            if (kept++ == 0) rt_log("video: no context while in the background: nothing is drawn");
            SDL_Delay(5);
            continue;
        }
        pause_test(std::chrono::duration<double>(Clock::now() - t0).count());
        set_test(std::chrono::duration<double>(Clock::now() - t0).count());
        take_options();
        if (g_vk) vk_try_turn(std::chrono::duration<double>(Clock::now() - t0).count());
        auto now = Clock::now();
        // WIIKIT_IBALT=FROM,EVERY: from second FROM on, on and off in turns of EVERY seconds: both measured in one run
        static const char* alt = std::getenv("WIIKIT_IBALT");
        if (alt) {
            static double from = 0, every = 0;
            if (every == 0 && (std::sscanf(alt, "%lf,%lf", &from, &every) != 2 || every <= 0)) every = 5;
            double t = std::chrono::duration<double>(now - t0).count();
            if (t >= from) ib_want = (long)((t - from) / every) % 2 == 0;
        }
        if (opt.quit_after > 0 && std::chrono::duration<double>(now - t0).count() > opt.quit_after) quit = true;
        if (cnt.presents >= 300) vk_well();
        if (cnt.presents >= 1800) driver_well();
        else if (g_vk && cnt.presents >= 10) {
            static const char* bad = std::getenv("WIIKIT_VKTEST");
            if (bad && !std::strcmp(bad, "crash")) { rt_log("video: a test ends the game here"); std::abort(); }
        }
        below_window();
        if (answer_question()) quit = true;
        if (quit) {
            vk_well();
            driver_well();
            slow_closing();
            slow_pictures_rest(800);
            slow_closed();
            if (record_stop) {                                 // the recording's last pictures
                record_stop();
                for (int i = 0; i < 1500 && !record_closed; ++i) SDL_Delay(10);
                rt_log("video: recording closed, %d pictures lost", record_lost);
            }
            rt_log("video: %llu frames, %llu presents, %llu draws, %llu programs (%llu linked, %llu from the shader cache)",
                   (unsigned long long)cnt.frames, (unsigned long long)cnt.presents,
                   (unsigned long long)cnt.draws, (unsigned long long)cnt.programs,
                   (unsigned long long)cnt.linked, (unsigned long long)cnt.cached);
            rt_log("video: draws that need a second blend colour: %llu; a logic operation: %llu; driver errors: %llu",
                   (unsigned long long)cnt.two_alphas, (unsigned long long)cnt.logic, (unsigned long long)(gl_errors + vkgl_faults()));
            if (g_vk) { vkgl_save(); rt_log("video: Vulkan: %u blocks of vertices, %llu faults", vtx_made, (unsigned long long)vkgl_faults()); }
            gx_report();
            std::fflush(stdout);
#ifdef __LLVM_INSTR_PROFILE_GENERATE                          // a build that records where the time goes: _Exit would lose it
            if (const char* to = std::getenv("WIIKIT_PROFILE_TO")) __llvm_profile_set_filename(to);      // (Android sets the environment after the library is in)
            rt_log("video: the recorded profile: %s", __llvm_profile_write_file() ? "NOT written" : "written");
#endif
            std::_Exit(0);
        }
        update_pad();
        {
            bool rel = want_relative && (SDL_GetWindowFlags(win) & SDL_WINDOW_INPUT_FOCUS);
            if (rel != SDL_GetWindowRelativeMouseMode(win)) SDL_SetWindowRelativeMouseMode(win, rel);
            float dx = 0, dy = 0;
            SDL_GetRelativeMouseState(&dx, &dy);
            if (rel) {
                std::lock_guard<std::mutex> lk(motion_mx);
                motion_x += dx; motion_y += dy;
            }
        }
        if (now - t_title >= std::chrono::seconds(1)) {
            double s = std::chrono::duration<double>(now - t_title).count();
            char buf[256];
            std::snprintf(buf, sizeof buf, "%s  |  %.1f fps, %.0f pictures a second%s", base_title.c_str(), (double)(cnt.frames - frames_then) / s,
                          (ibs.reals + ibs.betweens) / s, ib_want ? "  |  in-between frames on (F10)" : "");
            SDL_SetWindowTitle(win, buf);
            {
                std::lock_guard<std::mutex> lk(place_mx);
                std::snprintf(buf, sizeof buf, "%.1f|%.0f|%.0f|%g|%d", (double)(cnt.frames - frames_then) / s, (ibs.reals + ibs.betweens) / s,
                              ibs.waits ? ibs.wait_ms / ibs.waits : 0.0, Q / 4.0, chunk_scene ? 1 : 0);
                stats_now = buf;
            }
            if (g_vperf_on && cnt.frames > frames_then) {
                double f = (double)(cnt.frames - frames_then);
                auto ms = [&](std::atomic<uint64_t>& a) { return (double)a.exchange(0) / 1e6 / f; };
                double vtx = ms(g_vperf.vtx), tex = ms(g_vperf.tex), wait = ms(g_vperf.wait), draw = ms(g_vperf.draw),
                       pres = ms(g_vperf.present);
                rt_note("perf: %.1f fps; frame %.1f ms; game thread: vertices %.1f, textures %.1f, waiting for the renderer %.1f; "
                       "renderer %.1f, presenting %.1f ms", f / s, 1000.0 * s / f, vtx, tex, wait, draw, pres);
                if (uint64_t k = game_n.exchange(0)) rt_note("game thread: %.1f ms of work a frame, longest %.1f", (double)game_ns.exchange(0) / 1e6 / (double)k, (double)game_most.exchange(0) / 1e6);
                if (uint64_t k = gp_n.exchange(0)) rt_note("gp thread: %.1f ms of work a frame, longest %.1f", (double)gp_ns.exchange(0) / 1e6 / (double)k, (double)gp_most.exchange(0) / 1e6);
#ifdef __ANDROID__
                { std::string on; for (int i = 0; i < 16; ++i) if (const int k = game_core[i].exchange(0)) on += " " + std::to_string(i) + " x" + std::to_string(k); if (!on.empty()) rt_note("game thread on core:%s", on.c_str()); }
#endif
                // what a frame of the game asks for, whatever the machine
                static uint64_t was[8], drawn = 0;
                uint64_t n[8];
                gx_work(n);
                double g = (double)std::max<uint64_t>(1, n[5] - was[5]);
                rt_note("work: a frame: %.0f draws of the game in %.0f, %.0f vertices, %.0f display lists, %.1f EFB copies, %.2f texture uploads, %.0f state writes that change nothing, %.2f MB of textures checked%s; x%g",
                       (double)(n[0] - was[0]) / g, (double)(cnt.draws - drawn) / f, (double)(n[1] - was[1]) / g, (double)(n[2] - was[2]) / g,
                       (double)(n[3] - was[3]) / g, (double)(n[4] - was[4]) / g, (double)(n[6] - was[6]) / g, (double)(n[7] - was[7]) / g / 1048576, chunk_scene ? "; cutscene" : "", Q / 4.0);
                std::memcpy(was, n, sizeof was);
                drawn = cnt.draws;
            }
            if (slow_alt) {
                static double from = 0, every = 0, cpu = 0;
                if (every == 0 && (std::sscanf(slow_alt, "%lf,%lf", &from, &every) != 2 || every <= 0)) every = 8;
                const double t = std::chrono::duration<double>(now - t0).count(), used = (double)std::clock() / CLOCKS_PER_SEC;
                rt_log("alt: %.1f %s %.2f fps, %.1f new a second, longest gap %.1f ms, CPU %.3f cores", t, g_slow_on ? "on" : "off", (double)(cnt.frames - frames_then) / s, (ibs.reals + ibs.betweens) / s, ibs.gap_ms, (used - cpu) / s);
                cpu = used;
                const bool on = t < from || (long)((t - from) / every) % 2 == 0;
                if (on != g_slow_on) { slow_enable(on); g_vperf_on = on; }
            }
            slow_second((double)(cnt.frames - frames_then) / s, s);
            gpu_collect();
            if (g_vperf_on && g_vk) { vkgl_report(s, vk_try); rt_note("vulkan: copies nobody reads, left out: %d a second", (int)((double)std::exchange(vk_unread, 0) / s)); }
            if (g_vperf_on) ib_report(s);
            else ibs = IbStats{};
            frames_then = cnt.frames;
            t_title = now;
        }
        warm_poll();
        bool busy = false;
        for (int k = 0; k < 16; ++k) {
            Chunk c;
            {
                std::lock_guard<std::mutex> lk(qmx);
                if (q.empty()) break;
                c = std::move(q.front());
                q.pop_front();
            }
            if (c.readback) { if (c.copies) copies_readback(*c.copies); else if (c.copy) copy_readback(c.copy); else efb_readback(); busy = true; continue; }
            auto te = Clock::now();
            chunk_at = c.at;
            chunk_scene = c.scene;
            Bytes data = std::make_shared<Record>(std::move(c.data));
            exec(data);
            ib_spent += std::chrono::duration<double, std::milli>(Clock::now() - te).count();
            ib_not_work();
            if (data.use_count() == 1) c.data = std::move(*data);      // else the frame's record: kept until it is drawn again
            if (g_vperf_on) g_vperf.draw += (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - te).count();
            {
                std::lock_guard<std::mutex> lk(qmx);
                q_frames -= c.frames;
                c.data.clear();
                if (spare.size() < 16 && c.data.capacity()) spare.push_back(std::move(c.data));
            }
            q_space.notify_all();
            busy = true;
            if (retraces.load() != seen) break;
        }
        uint32_t r = retraces.load();
        if (r != seen) {
            seen = r;
            auto tp = Clock::now();
            present();
            ib_spent += std::chrono::duration<double, std::milli>(Clock::now() - tp).count();
            ib_not_work();
            if (g_vperf_on) g_vperf.present += (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - tp).count();
            busy = true;
        }
        if (!busy) SDL_WaitSemaphoreTimeout(wake, 5);
    }
}
