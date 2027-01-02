// wiikit runtime — the GX command stream: write-gather pipe, CPU FIFO, CP, PE,
// and the record the renderer draws from.
//
// The SDK writes GX commands to 0xCC008000; the pipe stores them in RAM at
// the PI's FIFO write pointer, wrapping between the FIFO's base and end. When
// that FIFO is linked to the graphics processor (CP control, GP link enable),
// the commands are also parsed here in order: CP and XF register loads (XF
// also from indexed arrays), BP writes, display-list calls (parsed from RAM),
// primitives, whose length comes from the vertex descriptor (VCD) and
// attribute format (VAT).
//
// The GP is always idle: it has consumed everything written. That answers
// what the SDK waits for: PE "draw done" and tokens, with their interrupts.
// Except at a FIFO breakpoint: there the GP stops, as on the console, and
// what the CPU writes beyond it waits until the breakpoint is moved or
// cleared. A game may pace itself so (a frame's end as the breakpoint, its
// draw-sync token just after: the token must not arrive before the game has
// let the GP past the frame).
// Whatever the renderer needs from guest memory is therefore read here, at
// the moment the game believes the GP read it (video.h): vertices decoded
// through the arrays, textures decoded to RGBA through TMEM's palettes and
// cached by content, and EFB copies remembered by address so that a texture
// read from there is the copy, kept on the host GPU.
#include "slow.h"
#include "rt.h"
#ifdef __ARM_FEATURE_AES
#include <arm_neon.h>
#endif
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <thread>
#include "gxtex.h"
#include "hdtex.h"
#include "video.h"
#include "snap.h"
#include <algorithm>
#include <memory>
#include <mutex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <unordered_map>
#include <map>
#include <vector>

namespace {

uint32_t pi_base, pi_end, pi_wptr;                 // PI CPU FIFO (physical addresses)
uint16_t cp_reg16[0x40];                           // CP MMIO, 0xCC000000
uint16_t pe_ctrl, pe_token;                        // PE MMIO: interrupt control, token
uint32_t cp[0x100];                                // CP internal registers (VCD, VAT, arrays)
uint32_t bp[0x100];
uint32_t xf[0x1058];
uint32_t bp_mask = 0xFFFFFF;
std::vector<uint8_t> stream;                       // bytes not yet parsed
size_t stream_want = 0;                            // what the command at its front needs, if known: not looked at before
bool desync = false;
std::vector<uint8_t> tmem(1 << 20);                // texture memory: only palettes are loaded here

struct Stats { uint64_t cmds, draws, verts, dls, copies, frames, done, uploads, peeks, readbacks, same, hashed; } st;

// WIIKIT_SAMESTATE=1: do the work that changes nothing after all, to compare:
// hand on state written again with the value it has, and check an EFB copy's
// bytes again at every binding.
const bool pass_same = std::getenv("WIIKIT_SAMESTATE") && std::getenv("WIIKIT_SAMESTATE")[0] == '1';

// WIIKIT_GXTRACE=N: every command of frame N (counted in XFB copies) to
// gxtrace_N.txt; F12 in the window asks for the next frame the same way
std::atomic<bool> trace_next{false};
std::atomic<bool> trace_maybe{std::getenv("WIIKIT_GXTRACE") != nullptr};      // asked at every command: false until a trace is wanted
FILE* trace_open() {
    static long want = std::getenv("WIIKIT_GXTRACE") ? std::atol(std::getenv("WIIKIT_GXTRACE")) : -1;
    static FILE* f = nullptr;
    if (!f && trace_next.exchange(false)) {
        want = (long)st.frames + 1;
        rt_log("gx: tracing frame %ld to gxtrace_%ld.txt", want, want);
    }
    if (want < 0 || (long)st.frames != want) {
        if (f && (long)st.frames > want) { std::fclose(f); f = nullptr; want = -1; }
        return nullptr;
    }
    if (!f) {
        char name[64];
        std::snprintf(name, sizeof name, "gxtrace_%ld.txt", want);
        f = std::fopen(name, "w");
    }
    return f;
}
inline FILE* trace_file() { return trace_maybe.load(std::memory_order_relaxed) ? trace_open() : nullptr; }
#define TRACE(...) do { if (FILE* tf_ = trace_file()) std::fprintf(tf_, __VA_ARGS__); } while (0)

// CP control: 0 GP read enable, 1 breakpoint enable, 2/3 overflow/underflow
// interrupt enable, 4 GP link enable, 5 breakpoint interrupt enable
bool linked() { return (cp_reg16[1] & 0x11) == 0x11; }
bool bp_enabled() { return (cp_reg16[1] & 0x3) == 0x3; }
uint32_t bp_addr() { return (uint32_t)(cp_reg16[0x1F] & 0x3FFF) << 16 | cp_reg16[0x1E]; }   // CP 0x3C, 0x3E

// Bursts the GP has not read: written past an enabled breakpoint. Each
// keeps the FIFO address it was written at; the GP stops at the burst the
// breakpoint names. With none held, the GP is at the write pointer.
struct Burst { uint32_t addr; uint8_t b[32]; };
std::vector<Burst> held;
uint32_t pi_wptr_addr() { return pi_wptr & 0x1FFFFFFFu; }

// ---- the GP's own thread (on Android; WIIKIT_GPTHREAD=0: without, 1: on the PC too) -------------
// As on the console, where the GP reads the FIFO while the game goes on: the bursts are queued, and
// a thread of its own parses them, unpacks the vertices and hands the record over. What the game
// waits for tells it the truth about that: a breakpoint is reached, the GP idle and its read pointer
// at the end only when the queue is worked off; tokens and draw-done come from the stream as ever.
// The parser's state, the record and the caches belong to that thread; the game's side touches them
// only after gp_drain() (reading the picture back).
#ifdef __ANDROID__
constexpr bool GP_OWN = true;
#else
constexpr bool GP_OWN = false;
#endif
const bool gp_own = std::getenv("WIIKIT_GPTHREAD") ? std::getenv("WIIKIT_GPTHREAD")[0] == '1' : GP_OWN;
// The queue is a chain of chunks. One side writes it (the guest thread that has the baton), one reads it (the GP's
// thread), so it needs no lock: what lies before gp_pushed is there. The next chunk is linked before anything in it
// counts as pushed; chunks read to the end go back over gp_spare.
constexpr size_t GP_CHUNK = 65536;
struct GpChunk {
    std::atomic<GpChunk*> next{nullptr};
    std::atomic<int64_t> mark[GP_CHUNK / 1024]{};  // when the stream got to each KB: the delay counts from there
    alignas(64) uint8_t b[GP_CHUNK];
};
GpChunk* const gp_first = new GpChunk;
GpChunk* gp_tail = gp_first;                       // the game's side
size_t gp_tail_at = 0;
GpChunk* gp_have = nullptr;
std::atomic<GpChunk*> gp_spare{nullptr};
struct GpMark { uint64_t at; std::chrono::steady_clock::time_point t; };
// bytes, since the start; apart in memory: one core writes the one, one the other
alignas(64) std::atomic<uint64_t> gp_pushed{0};
alignas(64) std::atomic<uint64_t> gp_done{0};
alignas(64) std::atomic<bool> gp_sleeping{false};
std::atomic<bool> gp_watched{false};               // a breakpoint is on, the game wants to hear of it
// WIIKIT_GPFAST=0: a burst takes the hardware's lock every time, and the GP's thread sleeps at once, as up to 0.7
const bool gp_fast = !(std::getenv("WIIKIT_GPFAST") && std::getenv("WIIKIT_GPFAST")[0] == '0');
std::mutex gp_mx;
std::condition_variable gp_cv;
// on the GP's thread: the marks of the block at hand, the stream's place at the end of what is being fed, and of the command
std::vector<GpMark> gp_now;
uint64_t gp_end = 0, gp_cmd = 0;
std::chrono::steady_clock::time_point gp_frame_at{};   // when the game had written the frame's end
uint32_t gp_pending() { return gp_own ? (uint32_t)(gp_pushed.load() - gp_done.load()) : 0; }
[[gnu::noinline]] void gp_chunk() {                // the game's side: on to a new one
    if (!gp_have) gp_have = gp_spare.exchange(nullptr, std::memory_order_acquire);
    GpChunk* c = gp_have;
    if (c) gp_have = c->next.load(std::memory_order_relaxed);
    else c = new GpChunk;
    c->next.store(nullptr, std::memory_order_relaxed);
    gp_tail->next.store(c, std::memory_order_release);
    gp_tail = c;
    gp_tail_at = 0;
}
[[gnu::noinline]] void gp_mark() {
    gp_tail->mark[gp_tail_at >> 10].store(GameClock::now().time_since_epoch().count(), std::memory_order_relaxed);
}
[[gnu::noinline]] void gp_wake() {
    gp_mark();                                     // all before it has been read: what comes now came now
    std::lock_guard<std::mutex> lk(gp_mx);
    gp_cv.notify_one();
}
inline void gp_push(const uint8_t* b) {            // a burst, 32 bytes
    if (gp_tail_at == GP_CHUNK) gp_chunk();
    if (!(gp_tail_at & 1023)) gp_mark();
    std::memcpy(gp_tail->b + gp_tail_at, b, 32);
    // No order between this store and that load: to have it, the processor waits here for all it has written to reach the
    // other cores, 5 % of the game's thread. The GP's thread looks again for itself (gp_thread) before it really sleeps.
    gp_pushed.store(gp_pushed.load(std::memory_order_relaxed) + 32, std::memory_order_release);
    if (gp_sleeping.load(std::memory_order_relaxed)) gp_wake();
    gp_tail_at += 32;
}

uint32_t gp_rptr() {
    uint32_t a = held.empty() ? pi_wptr_addr() : held.front().addr;
    uint32_t back = gp_pending();
    const uint32_t from = pi_base & 0x1FFFFFFFu, to = pi_end & 0x1FFFFFFFu;
    if (back && to > from && back < to - from) a = a - from >= back ? a - back : a - back + (to - from);
    return a;
}
bool bp_reached() { return bp_enabled() && !gp_pending() && gp_rptr() == bp_addr(); }
// The FIFO's watermarks (CP 0x28/0x2A high, 0x2C/0x2E low): while the GP is
// held, the CPU fills the FIFO; past the high one the CP raises its overflow
// interrupt and the SDK suspends the writing thread (GXSetCurrentGXThread's)
// until the GP has drained it below the low one, the underflow interrupt.
// Without them the CPU would write over what the GP has not read, and a
// breakpoint's address would come round again in what is held.
uint32_t held_bytes() { return (uint32_t)held.size() * 32; }
uint32_t cp_hiwater() { return (uint32_t)(cp_reg16[0x15] & 0x3FFF) << 16 | cp_reg16[0x14]; }
uint32_t cp_lowater() { return (uint32_t)(cp_reg16[0x17] & 0x3FFF) << 16 | cp_reg16[0x16]; }
bool cp_overflow() { return cp_hiwater() && held_bytes() > cp_hiwater(); }
bool cp_underflow() { return held_bytes() < cp_lowater(); }

uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
uint16_t be16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }

void warn_once(const char* what, uint32_t v) {
    static std::set<std::pair<const char*, uint32_t>> seen;
    if (seen.insert({what, v}).second) rt_log("gx: %s %X", what, v);
}

// guest physical range [a, a + n) is in MEM1 or MEM2
bool mem_ok(uint32_t a, size_t n) {
    return (a + n <= 0x01800000u) || (a >= 0x10000000u && a + n <= 0x14000000u);
}

// ---- the record ------------------------------------------------------------------------------
bool video = false;
Record rec;
int rec_frames = 0;

uint64_t rec_total = 0;                            // bytes ever recorded: what the EFB may have seen
uint8_t* grow(size_t n) {
    rec_total += n;
    size_t o = rec.size();
    rec.resize(o + n);
    return rec.data() + o;
}
template <class T> void put(T v) { std::memcpy(grow(sizeof v), &v, sizeof v); }
// Draws of one primitive in a row with nothing between them (no register,
// matrix or texture written) reach the renderer as one VC_DRAW of several
// pieces, drawn with one call. Skinned models come as thousands of strips of
// 4 to 10 vertices a frame, in runs between their matrix loads.
size_t draw_hdr = 0, draw_end = SIZE_MAX;          // the last VC_DRAW's offset; the record's size after it
VtxBlock* vtx_b = nullptr;                         // where the vertices go, and how far it is full
uint32_t vtx_at = 0, draw_from = 0;                // draw_from: where the last VC_DRAW's begin
VtxBlock* draw_home = nullptr;                     // the last VC_DRAW's vertices are a kept run's, in this block (run_draw), ...
uint32_t draw_to = 0;                              // ... and end here
// goes on with the last VC_DRAW if it can, else begins one
void draw_open(uint8_t prim, uint8_t flags) {
    if (rec.size() == draw_end && !draw_home && rec[draw_hdr + 1] == prim && rec[draw_hdr + 2] == flags) return;
    draw_home = nullptr;
    draw_hdr = rec.size();
    if (!vtx_b) { vtx_b = vtx_take(VTX_BLOCK); vtx_at = 0; }
    const uint32_t size = flags & VTX_SMALL ? sizeof(SVtx) : sizeof(GVtx);
    vtx_at = (vtx_at + size - 1) / size * size;
    if (vtx_at >= vtx_b->size) { vtx_drop(vtx_b); vtx_b = vtx_take(VTX_BLOCK); vtx_at = 0; }
    rec.use(vtx_b);
    draw_from = vtx_at;
    uint8_t* h = grow(VTX_HEAD);
    const uint32_t w[3] = {0, vtx_b->id, draw_from};
    h[0] = VC_DRAW, h[1] = prim, h[2] = flags;
    std::memcpy(h + 3, w, sizeof w);
}
// Room for `bytes` of vertices of the open draw. A draw is never cut in two
// (the in-between pictures know it again by its shape): where the block ends,
// what it has so far moves on to the next.
uint8_t* draw_room(size_t bytes) {
    if (vtx_at + bytes > vtx_b->size) {
        const uint32_t has = vtx_at - draw_from;
        VtxBlock* next = vtx_take((uint32_t)std::max<size_t>(VTX_BLOCK, has + bytes));
        std::memcpy(next->p, vtx_b->p + draw_from, has);
        vtx_drop(vtx_b);
        vtx_b = next;
        rec.use(next);
        draw_from = 0;
        vtx_at = has;
        const uint32_t w[2] = {next->id, 0};
        std::memcpy(&rec[draw_hdr + 7], w, sizeof w);
    }
    uint8_t* to = vtx_b->p + vtx_at;
    vtx_at += (uint32_t)bytes;
    rec.vbytes += bytes;
    rec_total += bytes;
    return to;
}
VtxBlock* tex_b = nullptr;                         // where new textures' pixels go: the chip copies them from there
uint32_t tex_at = 0;
uint8_t* tex_room(size_t bytes, uint32_t& at) {
    tex_at = (tex_at + 63) & ~63u;
    if (!tex_b || tex_at + bytes > tex_b->size) {
        if (tex_b) vtx_drop(tex_b);
        tex_b = vtx_take((uint32_t)std::max<size_t>(VTX_BLOCK, bytes));
        tex_at = 0;
    }
    rec.use(tex_b);
    at = tex_at;
    tex_at += (uint32_t)bytes;
    rec.vbytes += bytes;
    rec_total += bytes;
    return tex_b->p + at;
}
void draw_close(uint32_t more) {                   // so many pieces more in it
    uint32_t pieces;
    std::memcpy(&pieces, &rec[draw_hdr + 3], 4);
    pieces += more;
    std::memcpy(&rec[draw_hdr + 3], &pieces, 4);
    draw_end = rec.size();
}
// The record is handed over after the burst, outside the hardware lock
// (gx_submit_pending): video_submit may wait for the renderer, and while it
// waits the clock thread must still start the AI's audio blocks on time.
bool submit_pending = false;
void flush(bool force) {
    if (rec.empty() || (!force && rec.size() + rec.vbytes < (1u << 20))) return;
    submit_pending = true;
}

// Bytes named by a number: the textures' bytes are looked at again every
// frame, some 20 MB in a busy scene. Eight sums side by side, each 8 bytes a
// step, so that the processor need not wait for one multiplication to begin
// the next. Each step can be undone given its bytes: two texts that differ in
// one place never end the same.
uint64_t hash_chain(const uint8_t* p, size_t n, uint64_t h) {
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        std::memcpy(&w, p + i, 8);
        h = (h ^ w) * 0xFF51AFD7ED558CCDull;
        h ^= h >> 29;
    }
    for (; i < n; ++i) h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}
uint64_t hash_mem(const uint8_t* p, size_t n) {
    st.hashed += n;
    uint64_t h = 0x9E3779B97F4A7C15ull ^ n;
    size_t i = 0;
#ifdef __ARM_FEATURE_AES                                  // the processor's own mixing, 16 bytes at a time
    if (n >= 256) {
        uint8x16_t a[4];
        for (uint64_t k = 0; k < 4; ++k) a[k] = vreinterpretq_u8_u64(vcombine_u64(vcreate_u64(h + k * 0xC2B2AE3D27D4EB4Full), vcreate_u64(~h * (2 * k + 3))));
        for (; i + 64 <= n; i += 64)
            for (size_t k = 0; k < 4; ++k) a[k] = vaesmcq_u8(vaeseq_u8(a[k], vld1q_u8(p + i + 16 * k)));
        uint8_t all[64];
        for (size_t k = 0; k < 4; ++k) vst1q_u8(all + 16 * k, a[k]);
        h = hash_chain(all, sizeof all, h);
    }
#else
    if (n >= 256) {
        uint64_t a[8];
        for (uint64_t k = 0; k < 8; ++k) a[k] = h + k * 0xC2B2AE3D27D4EB4Full;
        for (; i + 64 <= n; i += 64) {
            uint64_t w[8];
            std::memcpy(w, p + i, 64);
            for (int k = 0; k < 8; ++k) a[k] = ((a[k] << 27 | a[k] >> 37) ^ w[k]) * 0x9FB21C651E98DF25ull;
        }
        h = hash_chain(reinterpret_cast<const uint8_t*>(a), sizeof a, h);
    }
#endif
    return hash_chain(p + i, n - i, h);
}
// WIIKIT_TEXCHECK=1: what hash_mem says of each texture ("changed", "the
// same") against a copy of its bytes
const bool tex_check = std::getenv("WIIKIT_TEXCHECK") && std::getenv("WIIKIT_TEXCHECK")[0] == '1';
uint64_t tex_checked = 0, tex_changed = 0, tex_wrong = 0;
void check_same(uint32_t id, const uint8_t* p, size_t n, bool same) {
    static std::unordered_map<uint32_t, std::vector<uint8_t>> kept;
    auto [it, fresh] = kept.try_emplace(id);
    const bool really = !fresh && it->second.size() == n && !std::memcmp(it->second.data(), p, n);
    if (!really) it->second.assign(p, p + n);
    if (fresh) return;
    ++tex_checked;
    tex_changed += !really;
    if (really != same && ++tex_wrong <= 5) rt_log("gx: texture %u: %s, but its sum says %s", id, really ? "the same" : "changed", same ? "the same" : "changed");
}

// ---- textures --------------------------------------------------------------------------------
// Decoded textures are cached by what names them (address, format, size,
// levels, palette) and re-uploaded when their bytes change. Bytes are hashed
// again only after GXInvalidateTexAll (BP 0x66), as TMEM's cache would load
// them again only then; a map's registers being rewritten makes it look again.
struct TexKey {
    uint32_t addr, shape, levels;
    uint64_t tlut;
    bool operator==(const TexKey& o) const {
        return addr == o.addr && shape == o.shape && levels == o.levels && tlut == o.tlut;
    }
};
struct TexKeyHash {
    size_t operator()(const TexKey& k) const {
        return (size_t)(k.addr * 0x9E3779B1u ^ k.shape * 0x85EBCA77u ^ k.levels ^ k.tlut);
    }
};
struct TexEntry { uint32_t id; uint64_t hash; uint32_t gen; uint32_t used = 0, bytes = 0, ups = 0; };    // used: the frame it was last bound in
std::unordered_map<TexKey, TexEntry, TexKeyHash> tcache;
uint32_t tex_next_id = 1, tex_gen = 1;
uint8_t tex_dirty = 0xFF;                          // maps whose binding must be looked at again
uint64_t map_bound[8];                             // what the renderer has on each map
TexEntry* map_entry[8];                            // its entry, if it is a texture (the map's nodes stay where they are)
uint32_t tex_frame = 0;
int tex_packed = 0;                                // g_tex_packed as this frame has it
uint64_t tex_bytes = 0, tex_most = 0, tex_dropped = 0;         // held by the renderer, decoded
struct { uint64_t sums, room, pixels, bytes; int n; } tex_new{};                // WIIKIT_PERF: what this frame's new ones took (perf's clock)

// gen, good: as a texture's, its bytes are looked at again only after GXInvalidateTexAll
struct CopyRec { size_t size; uint64_t hash; uint32_t fmt; int w, h; uint32_t gen; bool good; uint64_t made = 0; };   // made: the later, the higher
std::unordered_map<uint32_t, CopyRec> copies;      // EFB copies to texture, by address
// The copies whose memory is still the picture's: until the game frees it or hands it out again (gx_gone). The hash alone does not tell:
// the heap writes its links into a freed block, and they can be what stood there before the picture came.
std::mutex alive_mx;
std::map<uint32_t, uint32_t> alive;                // start, end

// texture format an EFB copy format produces in RAM (for its size)
uint32_t copy_tex_fmt(uint32_t cf) {
    static const uint8_t f[16] = {0, 1, 2, 3, 4, 5, 6, 1, 1, 1, 1, 3, 3, 1, 1, 1};
    return f[cf & 15];
}

uint32_t used_maps() {
    uint32_t gen = bp[0x00], used = 0;
    int ntev = (int)(gen >> 10 & 15) + 1, nind = (int)(gen >> 16 & 7);
    for (int s = 0; s < ntev; ++s) {
        uint32_t t = bp[0x28 + s / 2] >> (12 * (s & 1));
        if (t & 0x40) used |= 1u << (t & 7);
    }
    for (int i = 0; i < nind && i < 4; ++i) used |= 1u << (bp[0x27] >> (6 * i) & 7);
    return used;
}

void bind_map(int m) {
    int off = (m & 3) + (m >= 4 ? 0x20 : 0);
    uint32_t mode0 = bp[0x80 + off], mode1 = bp[0x84 + off], img0 = bp[0x88 + off],
             img1 = bp[0x8C + off], img3 = bp[0x94 + off], tlut = bp[0x98 + off];
    int w = (int)(img0 & 0x3FF) + 1, h = (int)(img0 >> 10 & 0x3FF) + 1;
    uint32_t fmt = img0 >> 20 & 15, addr = (img3 & 0xFFFFFF) << 5;
    if (img1 >> 21 & 1) warn_once("texture preloaded in TMEM (not modelled), map", m);

    auto c = copies.find(addr);
    if (c != copies.end() && (c->second.gen != tex_gen || pass_same)) {
        c->second.good = mem_ok(addr, c->second.size) && hash_mem(host(virt(addr)), c->second.size) == c->second.hash;
        c->second.gen = tex_gen;
    }
    if (c != copies.end() && c->second.good) {
        uint64_t tag = 1ull << 32 | addr;
        if (map_bound[m] != tag) {
            put<uint8_t>(VC_TEXEFB);
            put<uint8_t>((uint8_t)m);
            put<uint32_t>(addr);
            map_bound[m] = tag;
            map_entry[m] = nullptr;
        }
        return;
    }
    if (!gxtex_known(fmt)) { warn_once("unknown texture format", fmt); return; }

    int full = 1;
    while ((w >> full) || (h >> full)) ++full;
    int levels = 1;
    if (mode0 >> 5 & 3) {                          // a mipmapping minification filter
        levels = (int)((mode1 >> 8 & 0xFF) + 15) / 16 + 1;
        if (levels > full) levels = full;
    }
    size_t total = 0;
    for (int l = 0; l < levels; ++l) total += gxtex_size(fmt, std::max(1, w >> l), std::max(1, h >> l));
    if (!addr || !mem_ok(addr, total)) { warn_once("texture outside memory at", addr); return; }
    const uint8_t* src = host(virt(addr));

    const uint8_t* pal = nullptr;
    uint32_t tfmt = 0;
    uint64_t th = 0;
    if (gxtex_is_ci(fmt)) {
        uint32_t toff = (tlut & 0x3FF) << 9;
        size_t n = std::min<size_t>((size_t)gxtex_ci_entries(fmt) * 2, tmem.size() - toff);
        if (n < (size_t)gxtex_ci_entries(fmt) * 2) warn_once("palette past TMEM's end", toff);
        pal = &tmem[toff];
        tfmt = tlut >> 10 & 3;
        th = hash_mem(pal, n) ^ tfmt;
    }
    TexKey key{addr, fmt | (uint32_t)w << 4 | (uint32_t)h << 16, (uint32_t)levels, th};
    auto [it, fresh] = tcache.try_emplace(key, TexEntry{tex_next_id, 0, 0});
    if (fresh) ++tex_next_id;
    TexEntry& e = it->second;
    e.used = tex_frame;
    map_entry[m] = &e;
    if (fresh) {
        for (int l = 0; l < levels; ++l) e.bytes += (uint32_t)std::max(1, w >> l) * (uint32_t)std::max(1, h >> l) * 4;
        tex_bytes += e.bytes;
        tex_most = std::max(tex_most, tex_bytes);
    }
    bool upload = false;
    if (fresh || e.gen != tex_gen) {
        const uint64_t t0 = g_vperf_on ? vperf_now() : 0;
        uint64_t hh = hash_mem(src, total);
        if (g_vperf_on) tex_new.sums += vperf_now() - t0;
        if (tex_check) check_same(e.id, src, total, !fresh && hh == e.hash);
        upload = fresh || hh != e.hash;
        e.hash = hh;
        e.gen = tex_gen;
    }
    if (upload) {
        ++st.uploads;
        put<uint8_t>(VC_TEXUP);
        put<uint8_t>((uint8_t)m);
        put<uint32_t>(e.id);
        put<uint16_t>((uint16_t)w);
        put<uint16_t>((uint16_t)h);
        const bool packed = fmt == 14 && tex_packed && gxtex_cmpr_solid(src, total);
        put<uint8_t>((uint8_t)(levels | (packed ? TEX_PACKED : 0)));
        const uint8_t* s = src;
        const uint64_t t0 = g_vperf_on ? vperf_now() : 0;
        const size_t bytes = tex_pixels(w, h, levels | (packed ? TEX_PACKED : 0));
        tex_bytes = tex_bytes - e.bytes + bytes;
        e.bytes = (uint32_t)bytes;
        uint32_t at;
        uint8_t *const first = tex_room(bytes, at), *to = first;
        put<uint32_t>(tex_b->id);
        put<uint32_t>(at);
        const uint64_t t1 = g_vperf_on ? vperf_now() : 0;
        for (int l = 0; l < levels; ++l) {
            int lw = std::max(1, w >> l), lh = std::max(1, h >> l);
            if (packed) gxtex_bc1(lw, lh, s, to);
            else gxtex_decode(fmt, lw, lh, s, to, pal, tfmt);
            s += gxtex_size(fmt, lw, lh);
            to += packed ? gxtex_bc1_size(lw, lh) : (size_t)lw * lh * 4;
        }
        if (g_vperf_on) tex_new.room += t1 - t0, tex_new.pixels += vperf_now() - t1, tex_new.bytes += bytes, ++tex_new.n;
        static const char* dump = std::getenv("WIIKIT_TEXDUMP");     // debugging: uploads as PNGs
        static int dumped = 0;
        if (dump && !packed && dumped < 400 && w * h >= 4096) {
            char name[512];
            std::snprintf(name, sizeof name, "%s/tex_%04d_%08X_f%u_%dx%d.png", dump, dumped++, addr, fmt, w, h);
            write_png(name, w, h, first);
        }
        ++e.ups;
        if (hdtex_on() || hdtex_making()) {
            const size_t first_level = gxtex_size(fmt, w, h);
            const int entries = pal ? gxtex_ci_entries(fmt) : 0;
            const bool mips = (mode0 >> 5 & 3) != 0;
            if (hdtex_on()) hdtex_note(e.id, e.ups, fmt, w, h, mips, src, first_level, pal, entries);
            if (hdtex_making() && !packed) hdtex_make(fmt, w, h, mips, src, first_level, pal, entries, first);
        }
        map_bound[m] = e.id;
    } else if (map_bound[m] != e.id) {
        put<uint8_t>(VC_TEXBIND);
        put<uint8_t>((uint8_t)m);
        put<uint32_t>(e.id);
        map_bound[m] = e.id;
    }
}

// The game loads place after place at other addresses, and each texture there is one more to keep: those
// not bound for a minute are given back once all together pass the budget. One that comes again is decoded
// again. At a frame's end; WIIKIT_TEXBUDGET (MB) and WIIKIT_TEXIDLE (frames) are for tests.
void tex_give_back() {
    static const uint64_t budget = (std::getenv("WIIKIT_TEXBUDGET") ? (uint64_t)std::atoi(std::getenv("WIIKIT_TEXBUDGET")) : 256) << 20;
    static const uint32_t idle = std::getenv("WIIKIT_TEXIDLE") ? (uint32_t)std::atoi(std::getenv("WIIKIT_TEXIDLE")) : 1800;
    for (TexEntry* e : map_entry) if (e) e->used = tex_frame;      // bound once and left there
    ++tex_frame;
    if (g_vperf_on) {
        auto ms = [](uint64_t v) { return (double)v / 1e6; };
        if (tex_new.bytes >= 4u << 20) rt_note("gx: %d new textures in a frame, %.1f MB: sums %.1f ms, room %.1f, unpacking %.1f", tex_new.n, (double)tex_new.bytes / 1048576.0, ms(tex_new.sums), ms(tex_new.room), ms(tex_new.pixels));
        tex_new = {};
    }
    if (const int now = g_tex_packed; now != tex_packed) {         // changed: all of them once more, as they are bound
        tex_packed = now;
        for (auto& [k, e] : tcache) e.hash = ~e.hash, e.gen = 0;
        tex_dirty = 0xFF;
        rt_log("gx: textures %s", now ? "as the console has them, where the chip can" : "unpacked");
    }
    if (tex_bytes <= budget || tex_frame % 64) return;
    for (auto it = tcache.begin(); it != tcache.end();) {
        TexEntry& e = it->second;
        if (tex_frame - e.used <= idle) { ++it; continue; }
        put<uint8_t>(VC_TEXDROP);
        put<uint32_t>(e.id);
        tex_bytes -= e.bytes;
        ++tex_dropped;
        it = tcache.erase(it);
    }
}

void sync_textures() {
    uint32_t todo = used_maps() & tex_dirty;
    for (int m = 0; m < 8; ++m)
        if (todo >> m & 1) bind_map(m);
    tex_dirty &= (uint8_t)~todo;
}

// ---- vertices ----------------------------------------------------------------------------------
int fmt_size(uint32_t fmt) { return fmt == 0 || fmt == 1 ? 1 : fmt == 2 || fmt == 3 ? 2 : 4; }
int col_size(uint32_t fmt) { static const int s[8] = {2, 3, 4, 2, 3, 4, 4, 4}; return s[fmt & 7]; }

float comp(const uint8_t* q, uint32_t fmt, float sc) {
    switch (fmt) {
    case 0: return q[0] * sc;
    case 1: return (int8_t)q[0] * sc;
    case 2: return be16(q) * sc;
    case 3: return (int16_t)be16(q) * sc;
    default: { uint32_t u = be32(q); float f; std::memcpy(&f, &u, 4); return f; }
    }
}

void read_col(const uint8_t* q, uint32_t fmt, uint8_t* o) {
    switch (fmt) {
    case 0: { uint16_t v = be16(q);
              o[0] = (uint8_t)((v >> 11) << 3 | (v >> 13)); o[1] = (uint8_t)((v >> 5 & 63) << 2 | (v >> 9 & 3));
              o[2] = (uint8_t)((v & 31) << 3 | (v >> 2 & 7)); o[3] = 255; break; }
    case 1: case 2: o[0] = q[0]; o[1] = q[1]; o[2] = q[2]; o[3] = 255; break;
    case 3: { uint16_t v = be16(q);
              o[0] = (uint8_t)((v >> 12) * 17); o[1] = (uint8_t)((v >> 8 & 15) * 17);
              o[2] = (uint8_t)((v >> 4 & 15) * 17); o[3] = (uint8_t)((v & 15) * 17); break; }
    case 4: { uint32_t v = (uint32_t)q[0] << 16 | q[1] << 8 | q[2];
              for (int i = 0; i < 4; ++i) { uint32_t c = v >> (18 - 6 * i) & 63; o[i] = (uint8_t)(c << 2 | c >> 4); }
              break; }
    default: o[0] = q[0]; o[1] = q[1]; o[2] = q[2]; o[3] = q[3]; break;
    }
}

struct VtxFmt {
    uint32_t lo, hi;
    uint32_t pos_fmt, nrm_fmt, col_fmt[2], tc_fmt[8];
    int pos_n, tc_n[8];
    bool nbt, nidx3;
    float pos_sc, nrm_sc, tc_sc[8];
    uint8_t mtx_default[9];
    // from these, once for all draws until the CP's registers change:
    int size;                                      // bytes a vertex takes in the stream
    uint8_t flags;                                 // VTX_*
    SVtx blank;                                    // what a vertex holds before its attributes
    uint16_t at_pos, at_nrm, at_col[2], at_tc[8];  // where an attribute is in it
};

VtxFmt vtx_fmt(int v) {
    uint32_t a = cp[0x70 + v], b = cp[0x80 + v], c = cp[0x90 + v];
    VtxFmt f{};
    f.lo = cp[0x50];
    f.hi = cp[0x60];
    f.pos_n = (a & 1) ? 3 : 2;
    f.pos_fmt = a >> 1 & 7;
    f.pos_sc = 1.0f / (float)(1u << (a >> 4 & 31));
    f.nbt = a >> 9 & 1;
    f.nrm_fmt = a >> 10 & 7;
    f.nrm_sc = f.nrm_fmt == 4 ? 1.0f : fmt_size(f.nrm_fmt) == 1 ? 1.0f / 64 : 1.0f / 16384;
    f.nidx3 = a >> 31 & 1;
    f.col_fmt[0] = a >> 14 & 7;
    f.col_fmt[1] = a >> 18 & 7;
    const uint32_t t[8][3] = {{a >> 21 & 1, a >> 22 & 7, a >> 25 & 31}, {b & 1, b >> 1 & 7, b >> 4 & 31},
                              {b >> 9 & 1, b >> 10 & 7, b >> 13 & 31}, {b >> 18 & 1, b >> 19 & 7, b >> 22 & 31},
                              {b >> 27 & 1, b >> 28 & 7, c & 31},      {c >> 5 & 1, c >> 6 & 7, c >> 9 & 31},
                              {c >> 14 & 1, c >> 15 & 7, c >> 18 & 31}, {c >> 23 & 1, c >> 24 & 7, c >> 27 & 31}};
    for (int i = 0; i < 8; ++i) {
        f.tc_n[i] = t[i][0] ? 2 : 1;
        f.tc_fmt[i] = t[i][1];
        f.tc_sc[i] = 1.0f / (float)(1u << t[i][2]);
    }
    uint32_t ma = cp[0x30], mb = cp[0x40];
    f.mtx_default[0] = ma & 63;
    for (int i = 0; i < 4; ++i) f.mtx_default[1 + i] = (uint8_t)(ma >> (6 + 6 * i) & 63);
    for (int i = 0; i < 4; ++i) f.mtx_default[5 + i] = (uint8_t)(mb >> (6 * i) & 63);
    return f;
}

// bytes per vertex for vertex format `v`
int vertex_size(const VtxFmt& f) {
    auto index = [](uint32_t mode) { return mode == 2 ? 1 : mode == 3 ? 2 : 0; };
    int n = 0;
    for (int i = 0; i < 9; ++i) n += f.lo >> i & 1;
    uint32_t pos = f.lo >> 9 & 3, nrm = f.lo >> 11 & 3;
    n += pos == 1 ? f.pos_n * fmt_size(f.pos_fmt) : index(pos);
    if (nrm == 1) n += (f.nbt ? 9 : 3) * fmt_size(f.nrm_fmt);
    else n += index(nrm) * (f.nbt && f.nidx3 ? 3 : 1);
    for (int i = 0; i < 2; ++i) {
        uint32_t m = f.lo >> (13 + 2 * i) & 3;
        n += m == 1 ? col_size(f.col_fmt[i]) : index(m);
    }
    for (int i = 0; i < 8; ++i) {
        uint32_t m = f.hi >> (2 * i) & 3;
        n += m == 1 ? f.tc_n[i] * fmt_size(f.tc_fmt[i]) : index(m);
    }
    return n;
}

// an attribute's data: in the stream (direct) or in its array (indexed)
const uint8_t* fetch(uint32_t mode, int arr, int size, const uint8_t*& p, uint32_t sub = 0) {
    if (mode == 1) { const uint8_t* q = p; p += size; return q; }
    uint32_t idx;
    if (mode == 2) idx = *p++;
    else { idx = be16(p); p += 2; }
    return host(virt(cp[0xA0 + arr] + idx * cp[0xB0 + arr] + sub));
}

// WIIKIT_VTXFULL=1: every vertex a GVtx, as before there was an SVtx (to compare)
const bool vtx_full = std::getenv("WIIKIT_VTXFULL") && std::getenv("WIIKIT_VTXFULL")[0] == '1';
// WIIKIT_VTXCHECK=1: every SVtx compared with what decode_vertices makes of it
const bool vtx_check = std::getenv("WIIKIT_VTXCHECK") && std::getenv("WIIKIT_VTXCHECK")[0] == '1';
uint64_t vtx_checked = 0, vtx_wrong = 0;

VtxFmt fmts[8];
uint8_t fmt_stale = 0xFF;                          // formats to be worked out again
const VtxFmt& fmt_now(int v) {
    VtxFmt& f = fmts[v];
    if (!(fmt_stale >> v & 1)) return f;
    fmt_stale &= (uint8_t)~(1u << v);
    f = vtx_fmt(v);
    f.size = vertex_size(f);
    const uint32_t pos = f.lo >> 9 & 3, nrm = f.lo >> 11 & 3, col[2] = {f.lo >> 13 & 3, f.lo >> 15 & 3};
    f.flags = (uint8_t)((col[0] ? VTX_COL0 : 0) | (col[1] ? VTX_COL1 : 0) | (nrm ? VTX_NRM : 0) |
                        (nrm && f.nbt ? VTX_NBT : 0) | (f.lo & 0x1FF ? VTX_MTX : 0));
    auto bytes = [](uint32_t mode, int direct) { return mode == 1 ? direct : mode == 2 ? 1 : mode == 3 ? 2 : 0; };
    int at = __builtin_popcount(f.lo & 0x1FF);
    f.at_pos = (uint16_t)at; at += bytes(pos, f.pos_n * fmt_size(f.pos_fmt));
    f.at_nrm = (uint16_t)at; at += bytes(nrm, (f.nbt ? 9 : 3) * fmt_size(f.nrm_fmt)) * (nrm > 1 && f.nbt && f.nidx3 ? 3 : 1);
    for (int c = 0; c < 2; ++c) { f.at_col[c] = (uint16_t)at; at += bytes(col[c], col_size(f.col_fmt[c])); }
    for (int t = 0; t < 8; ++t) { f.at_tc[t] = (uint16_t)at; at += bytes(f.hi >> (2 * t) & 3, f.tc_n[t] * fmt_size(f.tc_fmt[t])); }
    if (vtx_full || (nrm && f.nbt) || (f.hi & 0xFFF0)) return f;
    f.flags |= VTX_SMALL;
    std::memset(&f.blank, 0, sizeof f.blank);
    std::memcpy(f.blank.mtx, f.mtx_default, 9);
    std::memset(f.blank.col, 255, 8);              // a missing colour reads as white
    return f;
}

// One attribute of all of a draw's vertices: put(where it goes, where it is).
template <class P> inline void each_vertex(uint32_t mode, int arr, const uint8_t* q, int size, uint32_t count, uint8_t* o, P put) {
    if (mode == 1) {
        for (uint32_t k = 0; k < count; ++k, q += size, o += sizeof(SVtx)) put(o, q);
        return;
    }
    const uint32_t base = cp[0xA0 + arr], step = cp[0xB0 + arr];
    if (mode == 2) for (uint32_t k = 0; k < count; ++k, q += size, o += sizeof(SVtx)) put(o, (const uint8_t*)host(virt(base + *q * step)));
    else for (uint32_t k = 0; k < count; ++k, q += size, o += sizeof(SVtx)) put(o, (const uint8_t*)host(virt(base + be16(q) * step)));
}
// N components of an attribute, by its format: the same numbers as comp()'s
template <int N, class E> inline void each_comps(uint32_t fmt, float sc, E each) {
    switch (fmt) {
    case 1: each([sc](uint8_t* o, const uint8_t* q) { float v[N]; for (int i = 0; i < N; ++i) v[i] = (int8_t)q[i] * sc; std::memcpy(o, v, sizeof v); }); break;
    case 3: each([sc](uint8_t* o, const uint8_t* q) {
                uint16_t w[N];
                std::memcpy(w, q, sizeof w);
                float v[N];
                for (int i = 0; i < N; ++i) v[i] = (int16_t)__builtin_bswap16(w[i]) * sc;
                std::memcpy(o, v, sizeof v); }); break;
    case 0: case 2: each([sc, fmt](uint8_t* o, const uint8_t* q) { float v[N]; for (int i = 0; i < N; ++i) v[i] = comp(q + i * (fmt ? 2 : 1), fmt, sc); std::memcpy(o, v, sizeof v); }); break;
    default: each([](uint8_t* o, const uint8_t* q) {
                 uint32_t w[N];
                 std::memcpy(w, q, sizeof w);
                 for (int i = 0; i < N; ++i) w[i] = __builtin_bswap32(w[i]);
                 std::memcpy(o, w, sizeof w); }); break;
    }
}

void decode_small(const VtxFmt& f, const uint8_t* p, uint32_t count, uint8_t* out) {
    for (uint32_t k = 0; k < count; ++k) std::memcpy(out + k * sizeof(SVtx), &f.blank, sizeof(SVtx));
    if (f.lo & 0x1FF)
        for (uint32_t k = 0; k < count; ++k) {
            const uint8_t* q = p + (size_t)k * f.size;
            uint8_t* o = out + k * sizeof(SVtx) + offsetof(SVtx, mtx);
            for (uint32_t m = f.lo & 0x1FF; m; m &= m - 1) o[__builtin_ctz(m)] = *q++;
        }
    if (uint32_t mode = f.lo >> 9 & 3) {
        auto each = [&](auto put) { each_vertex(mode, 0, p + f.at_pos, f.size, count, out + offsetof(SVtx, pos), put); };
        if (f.pos_n == 3) each_comps<3>(f.pos_fmt, f.pos_sc, each);
        else each_comps<2>(f.pos_fmt, f.pos_sc, each);
    }
    if (uint32_t mode = f.lo >> 11 & 3)
        each_comps<3>(f.nrm_fmt, f.nrm_sc, [&](auto put) { each_vertex(mode, 1, p + f.at_nrm, f.size, count, out + offsetof(SVtx, nrm), put); });
    for (int c = 0; c < 2; ++c)
        if (uint32_t mode = f.lo >> (13 + 2 * c) & 3) {
            const uint32_t fmt = f.col_fmt[c];
            each_vertex(mode, 2 + c, p + f.at_col[c], f.size, count, out + offsetof(SVtx, col) + 4 * c,
                        [fmt](uint8_t* o, const uint8_t* q) { read_col(q, fmt, o); });
        }
    for (int t = 0; t < 2; ++t)
        if (uint32_t mode = f.hi >> (2 * t) & 3) {
            auto each = [&](auto put) { each_vertex(mode, 4 + t, p + f.at_tc[t], f.size, count, out + offsetof(SVtx, tc) + 8 * t, put); };
            if (f.tc_n[t] == 2) each_comps<2>(f.tc_fmt[t], f.tc_sc[t], each);
            else each_comps<1>(f.tc_fmt[t], f.tc_sc[t], each);
        }
}

void decode_vertices(const VtxFmt& f, const uint8_t* p, uint32_t count, GVtx* out) {
    uint32_t pos = f.lo >> 9 & 3, nrm = f.lo >> 11 & 3, col[2] = {f.lo >> 13 & 3, f.lo >> 15 & 3};
    int nsz = fmt_size(f.nrm_fmt);
    for (uint32_t k = 0; k < count; ++k) {
        GVtx& v = out[k];
        std::memset(&v, 0, sizeof v);
        for (int i = 0; i < 9; ++i) v.mtx[i] = (f.lo >> i & 1) ? *p++ : f.mtx_default[i];
        if (pos) {
            const uint8_t* q = fetch(pos, 0, f.pos_n * fmt_size(f.pos_fmt), p);
            for (int i = 0; i < f.pos_n; ++i) v.pos[i] = comp(q + i * fmt_size(f.pos_fmt), f.pos_fmt, f.pos_sc);
        }
        if (nrm) {
            float* dst[3] = {v.nrm, v.bin, v.tan};
            if (f.nbt && f.nidx3 && nrm != 1) {
                for (int j = 0; j < 3; ++j) {
                    const uint8_t* q = fetch(nrm, 1, 0, p, (uint32_t)(j * 3 * nsz));
                    for (int i = 0; i < 3; ++i) dst[j][i] = comp(q + i * nsz, f.nrm_fmt, f.nrm_sc);
                }
            } else {
                int n = f.nbt ? 3 : 1;
                const uint8_t* q = fetch(nrm, 1, 3 * n * nsz, p);
                for (int j = 0; j < n; ++j)
                    for (int i = 0; i < 3; ++i) dst[j][i] = comp(q + (j * 3 + i) * nsz, f.nrm_fmt, f.nrm_sc);
            }
        }
        for (int c = 0; c < 2; ++c) {
            if (col[c]) read_col(fetch(col[c], 2 + c, col_size(f.col_fmt[c]), p), f.col_fmt[c], v.col[c]);
            else std::memset(v.col[c], 255, 4);    // a missing colour reads as white
        }
        for (int t = 0; t < 8; ++t) {
            uint32_t m = f.hi >> (2 * t) & 3;
            if (!m) continue;
            int cs = fmt_size(f.tc_fmt[t]);
            const uint8_t* q = fetch(m, 4 + t, f.tc_n[t] * cs, p);
            for (int i = 0; i < f.tc_n[t]; ++i) v.tc[t][i] = comp(q + i * cs, f.tc_fmt[t], f.tc_sc[t]);
        }
    }
}

void decode(const VtxFmt& f, const uint8_t* p, uint32_t count, uint8_t* out) {
    if (!(f.flags & VTX_SMALL)) { decode_vertices(f, p, count, reinterpret_cast<GVtx*>(out)); return; }
    decode_small(f, p, count, out);
    if (!vtx_check) return;
    static std::vector<GVtx> full;
    full.resize(count);
    decode_vertices(f, p, count, full.data());
    for (uint32_t k = 0; k < count; ++k) {
        GVtx g;
        vtx_widen(out + k * sizeof(SVtx), g);
        ++vtx_checked;
        if (std::memcmp(&g, &full[k], sizeof g) && ++vtx_wrong <= 5)
            rt_log("gx: a vertex decoded wrong: vcd %05X %04X, vat %08X", f.lo, f.hi, cp[0x70]);
    }
}

// ---- runs of draws kept unpacked ----------------------------------------------------------------
// A level's display lists come again every frame: in a big scene 400,000
// vertices, most the same as the frame before. A run - the draws of one
// vertex format that follow each other in a display list - is kept as it went
// into the record, and goes in again as long as nothing it was
// made of has changed: the format, the arrays' places (Run::key), the list's
// bytes and the bytes of the arrays between the lowest and highest index it
// uses (Run::sum, hash_mem's). Kept from the second time it is seen; one that
// changes again and again (vertices the game moves itself) is left alone for a
// while. WIIKIT_VTXCACHE=0: none of this; WIIKIT_VTXCHECK=1: each run put in
// again is also unpacked again, and compared.
// The vertices kept lie in blocks as the record's do (homes), so the renderer
// takes them from there: nothing is copied. What is written there stays as it
// is until nobody holds the block; a run made anew gets a new place.
// WIIKIT_VTXHOME=0: kept apart, and copied into the record each time.
const bool run_cache = !(std::getenv("WIIKIT_VTXCACHE") && std::getenv("WIIKIT_VTXCACHE")[0] == '0') && !vtx_full;
constexpr size_t RUN_BYTES_MAX = 128u << 20;       // of vertices kept
constexpr uint32_t RUN_VERTS_MIN = 16;
const bool run_homes = !(std::getenv("WIIKIT_VTXHOME") && std::getenv("WIIKIT_VTXHOME")[0] == '0');
constexpr uint32_t HOMES_MAX = 2 * (RUN_BYTES_MAX / VTX_BLOCK);          // blocks: twice what would do, for the holes in them
struct RunKey {
    const uint8_t* at;
    uint32_t r[36];                                // VCD, VAT, default matrices, the arrays' bases and strides
    bool operator==(const RunKey& o) const { return at == o.at && !std::memcmp(r, o.r, sizeof r); }
};
struct RunGroup { uint8_t prim; uint32_t pieces; size_t bytes; };       // draws of one primitive in a row: one VC_DRAW
struct Run {
    uint32_t len = 0, verts = 0, draws = 0;        // its bytes in the list, ...
    uint64_t sum = 0;
    std::vector<std::pair<const uint8_t*, size_t>> from;                 // what it reads of the arrays
    std::vector<RunGroup> groups;
    std::vector<uint32_t> counts;                  // of each piece
    uint8_t* data = nullptr;                       // the pieces' vertices, as in a block; there it is, or on the heap
    VtxBlock* home = nullptr;
    uint32_t home_at = 0;
    size_t bytes = 0;
    uint64_t used = 0, rest = 0;                   // frames: last used; left alone until
    int changed = 0;
    bool seen = false;                             // once at least as it is now
};
struct RunKeyHash {
    size_t operator()(const RunKey& k) const {
        uint64_t h = (uint64_t)(uintptr_t)k.at * 0x9E3779B97F4A7C15ull;
        for (int i = 0; i < 36; i += 2) { h = (h ^ ((uint64_t)k.r[i] << 32 | k.r[i + 1])) * 0xFF51AFD7ED558CCDull; h ^= h >> 32; }
        return (size_t)h;
    }
};
std::unordered_map<RunKey, Run, RunKeyHash> runs;
size_t run_bytes = 0;
uint64_t run_hits = 0, run_verts = 0, run_made = 0, run_changed = 0, run_checked = 0, run_wrong = 0;
bool run_checking = false;                         // WIIKIT_VTXCHECK: the old way, to compare
uint64_t rec_checked = 0, rec_wrong = 0;
uint64_t run_moved = 0;
uint64_t run_poked = 0, run_missed = 0;            // WIIKIT_VTXCHECK: a byte altered on purpose; not noticed
uint64_t run_why[5];                               // vertices not kept: sent without a list, first sight, few, from all over, changing
const uint8_t *run_direct = nullptr, *run_direct_end = nullptr;          // draws found not worth it: unpacked one by one

VtxBlock* home_b = nullptr;                        // the block being filled, ...
uint32_t home_to = 0, homes = 0;                   // ... how far; blocks that runs lie in
std::vector<uint32_t> home_runs;                   // runs in each block, by its id
void run_room(Run& r, uint32_t vsize, bool at_home) {
    run_bytes += r.bytes;
    if (!at_home || r.bytes > VTX_BLOCK - vsize) { r.data = new uint8_t[r.bytes]; return; }
    uint32_t at = (home_to + vsize - 1) / vsize * vsize;
    if (!home_b || at + r.bytes > home_b->size) {
        if (home_b) vtx_drop(home_b);
        home_b = vtx_take(VTX_BLOCK);
        at = 0;
        if (home_runs.size() <= home_b->id) home_runs.resize(home_b->id + 64);
    }
    home_to = at + (uint32_t)r.bytes;
    homes += !home_runs[home_b->id]++;
    ++home_b->refs;
    r.home = home_b;
    r.home_at = at;
    r.data = home_b->p + at;
}
void run_drop(Run& r) {
    run_bytes -= r.bytes;
    if (r.home) { homes -= !--home_runs[r.home->id]; vtx_drop(r.home); }
    else delete[] r.data;
    r.data = nullptr;
    r.home = nullptr;
    r.bytes = 0;
}
void runs_frame() {                                // once a frame: what was not used for long goes
    const bool full = run_bytes > RUN_BYTES_MAX || homes > HOMES_MAX;
    if (st.frames % 64 && !full) return;
    const uint64_t keep = full ? 3 : 600;
    for (auto it = runs.begin(); it != runs.end();) {
        if (it->second.used + keep >= st.frames) { ++it; continue; }
        run_drop(it->second);
        it = runs.erase(it);
    }
    if (homes > HOMES_MAX * 3 / 4 && full) {           // a few in each block: all are made again, side by side
        for (auto& [k, r] : runs) if (r.data) run_drop(r);
        ++run_moved;
    }
}

// what each indexed attribute reads: mode, where its index is, array, bytes
template <class E> void each_array(const VtxFmt& f, E each) {
    if (uint32_t m = f.lo >> 9 & 3; m > 1) each(m, f.at_pos, 0, f.pos_n * fmt_size(f.pos_fmt));
    if (uint32_t m = f.lo >> 11 & 3; m > 1)            // (binormal and tangent: with it, or each with an index of its own)
        for (int j = 0; j < (f.nbt && f.nidx3 ? 3 : 1); ++j) each(m, (uint16_t)(f.at_nrm + j * (m - 1)), 1, (f.nbt ? 9 : 3) * fmt_size(f.nrm_fmt));
    for (int c = 0; c < 2; ++c)
        if (uint32_t m = f.lo >> (13 + 2 * c) & 3; m > 1) each(m, f.at_col[c], 2 + c, col_size(f.col_fmt[c]));
    for (int t = 0; t < 8; ++t)
        if (uint32_t m = f.hi >> (2 * t) & 3; m > 1) each(m, f.at_tc[t], 4 + t, f.tc_n[t] * fmt_size(f.tc_fmt[t]));
}
uint64_t run_sum(const Run& r, const uint8_t* p) {
    uint64_t h = hash_mem(p, r.len);
    for (auto& [q, n] : r.from) h = (h << 7 | h >> 57) * 0x9FB21C651E98DF25ull ^ hash_mem(q, n);
    return h;
}
// the run's draws, unpacked into its data; false: not to be kept
bool run_make(Run& r, const VtxFmt& f, const uint8_t* p, bool at_home) {
    r.from.clear();
    r.groups.clear();
    r.counts.clear();
    const size_t vsize = f.flags & VTX_SMALL ? sizeof(SVtx) : sizeof(GVtx);
    bool ok = true;
    size_t reads = r.len;
    each_array(f, [&](uint32_t mode, uint16_t at, int arr, int size) {
        uint32_t lo = 0xFFFFFFFF, hi = 0;
        for (size_t o = 0; o < r.len;) {
            const uint32_t n = be16(p + o + 1);
            const uint8_t* q = p + o + 3 + at;
            if (mode == 2) for (uint32_t k = 0; k < n; ++k, q += f.size) { lo = std::min<uint32_t>(lo, *q); hi = std::max<uint32_t>(hi, *q); }
            else for (uint32_t k = 0; k < n; ++k, q += f.size) { uint32_t i = be16(q); lo = std::min(lo, i); hi = std::max(hi, i); }
            o += 3 + (size_t)n * f.size;
        }
        const uint32_t base = cp[0xA0 + arr], step = cp[0xB0 + arr], first = base + lo * step;
        const size_t n = (size_t)(hi - lo) * step + (size_t)size;
        if (!mem_ok(first & 0x1FFFFFFF, n)) { ok = false; return; }
        r.from.emplace_back(host(virt(first)), n);
        reads += n;
    });
    if (!ok || reads > (size_t)r.verts * vsize * 2) return false;      // a few vertices from all over an array: checking costs more than it saves
    std::sort(r.from.begin(), r.from.end());                                 // attributes side by side in one array: once
    size_t w = 0;
    for (size_t i = 1; i < r.from.size(); ++i) {
        auto& a = r.from[w];
        auto& b = r.from[i];
        if (b.first <= a.first + a.second) a.second = std::max(a.second, (size_t)(b.first + b.second - a.first));
        else r.from[++w] = b;
    }
    if (!r.from.empty()) r.from.resize(w + 1);
    r.bytes = (size_t)r.verts * vsize;
    run_room(r, (uint32_t)vsize, at_home);
    uint8_t* out = r.data;
    for (size_t o = 0; o < r.len;) {
        const uint8_t prim = p[o] & 0xF8;
        const uint32_t n = be16(p + o + 1);
        if (n) {                                                           // (an empty draw leaves nothing in the record)
            if (r.groups.empty() || r.groups.back().prim != prim) r.groups.push_back({prim, 0, 0});
            r.counts.push_back(n);
            decode(f, p + o + 3, n, out);
            const size_t b = (size_t)n * vsize;
            out += b;
            ++r.groups.back().pieces;
            r.groups.back().bytes += b;
        }
        o += 3 + (size_t)n * f.size;
    }
    r.sum = run_sum(r, p);
    ++run_made;
    return true;
}

// The run at p, if it is kept or can be: its length, or 0 for a draw to be unpacked by itself.
size_t run_draw(const uint8_t* p, size_t n) {
    if (p >= run_direct && p < run_direct_end) return 0;
    const int v = p[0] & 7;
    const VtxFmt& f = fmt_now(v);
    RunKey key{p, {f.lo, f.hi, cp[0x70 + v], cp[0x80 + v], cp[0x90 + v], cp[0x30], cp[0x40], 0}};
    int k = 8;
    each_array(f, [&](uint32_t, uint16_t, int arr, int) { key.r[k++] = cp[0xA0 + arr]; key.r[k++] = cp[0xB0 + arr]; });
    auto [it, fresh] = runs.try_emplace(key);
    Run& r = it->second;
    (void)fresh;
    const bool first = !r.seen;
    r.seen = true;
    r.used = st.frames;
    auto direct = [&](size_t len) { run_direct = p; run_direct_end = p + len; return (size_t)0; };
    if (first || !r.data) {                                                // how far does it go?
        if (!first && r.rest > st.frames) { run_why[4] += r.verts; return direct(r.len); }
        size_t o = 0;
        uint32_t verts = 0, draws = 0;
        while (o + 3 <= n && p[o] >= 0x80 && p[o] < 0xC0 && (p[o] & 7) == v) {
            const uint32_t c = be16(p + o + 1);
            const size_t len = 3 + (size_t)c * f.size;
            if (o + len > n) break;
            o += len;
            verts += c;
            draws += c != 0;
        }
        r.len = (uint32_t)o;
        r.verts = verts;
        r.draws = draws;
        if (!o) return 0;
        if (first || verts < RUN_VERTS_MIN || run_bytes > RUN_BYTES_MAX) { run_why[verts < RUN_VERTS_MIN ? 2 : 1] += verts; return direct(o); }
        if (!run_make(r, f, p, run_homes)) { r.rest = st.frames + 600; run_why[3] += verts; return direct(o); }
    } else {
        if (r.len > n) return 0;
        if (run_sum(r, p) != r.sum) {
            ++run_changed;
            run_drop(r);
            r.seen = false;
            if (++r.changed >= 3) { r.changed = 0; r.rest = st.frames + 120; r.seen = true; }
            return direct(r.len);
        }
        ++run_hits;
        run_verts += r.verts;
        if (vtx_check) {
            Run again;
            again.len = r.len, again.verts = r.verts, again.draws = r.draws;
            ++run_checked;
            const bool made = run_make(again, f, p, false);
            --run_made;
            if ((!made || again.bytes != r.bytes || again.counts != r.counts || std::memcmp(again.data, r.data, r.bytes)) && ++run_wrong <= 5)
                rt_log("gx: a run kept is not what its list says now: vcd %05X %04X, %u vertices", f.lo, f.hi, r.verts);
            run_drop(again);
            if (run_checked % 101 == 0) {                                  // would a change be seen? one byte, then as it was
                static uint32_t dice = 1;
                auto poke = [&](const uint8_t* q, size_t len) {
                    dice = dice * 1664525u + 1013904223u;
                    uint8_t* b = const_cast<uint8_t*>(q) + dice % len;
                    const uint8_t old = *b;
                    *b = (uint8_t)(old ^ (1u << (dice >> 29)));
                    ++run_poked;
                    run_missed += run_sum(r, p) == r.sum;
                    *b = old;
                };
                poke(p, r.len);
                for (auto& [q, len] : r.from) poke(q, len);
            }
        }
    }
    const uint8_t* from = r.data;
    const uint32_t* counts = r.counts.data();
    const bool stay = r.home;
    uint32_t at = r.home_at;
    if (stay && !r.groups.empty()) rec.use(r.home);
    for (const RunGroup& g : r.groups) {                                   // as parse() does it
        if (stay) {
            if (!(rec.size() == draw_end && draw_home == r.home && draw_to == at && rec[draw_hdr + 1] == g.prim && rec[draw_hdr + 2] == f.flags)) {
                draw_hdr = rec.size();
                draw_home = r.home;
                uint8_t* h = grow(VTX_HEAD);
                const uint32_t w[3] = {0, r.home->id, at};
                h[0] = VC_DRAW, h[1] = g.prim, h[2] = f.flags;
                std::memcpy(h + 3, w, sizeof w);
            }
            draw_to = at += (uint32_t)g.bytes;
            rec.vbytes += g.bytes;
            rec_total += g.bytes;
        } else {
            draw_open(g.prim, f.flags);
            std::memcpy(draw_room(g.bytes), from, g.bytes);
        }
        from += g.bytes;
        std::memcpy(grow(g.pieces * 4), counts, g.pieces * 4);
        counts += g.pieces;
        draw_close(g.pieces);
    }
    st.draws += r.draws;
    st.verts += r.verts;
    flush(false);
    return r.len;
}

// ---- BP ----------------------------------------------------------------------------------------
void efb_copy(uint32_t v) {
    if (v >> 14 & 1) {                                 // to the XFB: the frame is done
        ++st.frames;
        runs_frame();
        if (video) {
            tex_give_back();
            put<uint8_t>(VC_FRAME);
            ++rec_frames;
            if (gp_own) {                              // the last mark before this command: at most a KB of commands too early
                gp_frame_at = gp_now.empty() ? GameClock::now() : gp_now.front().t;
                for (const GpMark& m : gp_now) { if (m.at > gp_cmd) break; gp_frame_at = m.t; }
            }
            flush(true);
        }
        return;
    }
    uint32_t dest = (bp[0x4B] & 0xFFFFFF) << 5;
    int w = (int)(bp[0x4A] & 0x3FF) + 1, h = (int)(bp[0x4A] >> 10 & 0x3FF) + 1;
    if (v >> 9 & 1) { w = (w + 1) / 2; h = (h + 1) / 2; }
    uint32_t tpf = v >> 3 & 15, real = tpf / 2 + (tpf & 1) * 8;
    size_t size = gxtex_size(copy_tex_fmt(real), w, h);
    if (mem_ok(dest, size)) copies[dest] = CopyRec{size, hash_mem(host(virt(dest)), size), copy_tex_fmt(real), w, h, tex_gen, true, st.copies};
    { std::lock_guard<std::mutex> lk(alive_mx); alive[dest] = dest + (uint32_t)size; }
    tex_dirty = 0xFF;
}

// State written again with the value it has changes nothing: not handed on, it
// does not end a run of strips drawn with one call either. (The first write of
// each always is; so is what does something when written.)
uint8_t bp_known[256], xf_known[0x1058];
uint32_t bp_tev[2][8];                             // 0xE0-0xE7 hold two sets of colours each, by bit 23: the last of either
bool bp_acts(uint32_t reg) {
    return (reg >= 0x45 && reg <= 0x48) || reg == 0x52 || reg == 0x55 || reg == 0x56 || (reg >= 0x63 && reg <= 0x67);
}

// A token with its interrupt. The game counts them; one the next runs over before the game has taken it
// is lost. Without a thread of their own they came one by one, each at a burst.
// draw dones: put into the record, told by the renderer, still to come from before a load; and not handed over yet
std::atomic<uint32_t> done_asked{0}, done_reached{0}, done_old{0};
uint32_t done_in_rec = 0;
uint64_t gp_tokens = 0, gp_over = 0, gp_token_waits = 0, pe_both = 0, pe_lost = 0;      // both: token and draw done waiting together; lost: cleared together
const bool gp_late_token = std::getenv("WIIKIT_GPBOTH") != nullptr;      // tests: a token says nothing by itself, so it meets the draw done
const bool gp_token_wait = !(std::getenv("WIIKIT_GPTOKENS") && std::getenv("WIIKIT_GPTOKENS")[0] == '0');
void gp_token(uint16_t val) {
    ++gp_tokens;
    if (gp_own && gp_token_wait) {
        auto open = [] { bool o = false; hw_run_locked([&] { o = (pe_ctrl & 4) && (pe_ctrl & 1); }); return o; };
        if (open()) {                                  // as the GP on the console, whose tokens are apart: the last one is taken first
            ++gp_token_waits;
            for (int i = 0; i < 200 && open(); ++i) std::this_thread::sleep_for(std::chrono::microseconds(50));
        }
    }
    hw_run_locked([&] {
        if ((pe_ctrl & 4) && (pe_ctrl & 1)) ++gp_over;
        pe_token = val;
        if (pe_ctrl & 8) ++pe_both;
        pe_ctrl |= 4;
        if (!gp_late_token) os_raise();
    });
}

void bp_write(uint32_t v) {
    uint32_t reg = v >> 24, val = v & 0xFFFFFF;
    if (reg == 0xFE) { bp_mask = val; return; }
    uint32_t was = bp[reg];
    bp[reg] = (bp[reg] & ~bp_mask) | (val & bp_mask);
    bp_mask = 0xFFFFFF;
    TRACE("BP %02X %06X\n", reg, bp[reg]);
    switch (reg) {
    case 0x45:                                                        // PE_DONE: draw done
        // when the renderer gets there, as the GP would: the game waits
        // for it asleep (GXWaitDrawDone), and its other threads (the
        // disc, the sound stream) run meanwhile
        if (video) { ++done_asked; ++done_in_rec; put<uint8_t>(VC_DRAWDONE); flush(true); return; }
        hw_run_locked([] { if (pe_ctrl & 4) ++pe_both; pe_ctrl |= 8; ++st.done; os_raise(); });
        return;
    case 0x47: pe_token = (uint16_t)val; return;                      // token
    case 0x48: gp_token((uint16_t)val); return;   // token + interrupt
    case 0x64: return;                                                // TLUT source address
    case 0x65: {                                                      // load a TLUT into TMEM
        uint32_t src = (bp[0x64] & 0xFFFFFF) << 5, dst = (val & 0x3FF) << 9, n = (val >> 10 & 0x7FF) << 5;
        if (dst + n <= tmem.size() && mem_ok(src, n)) std::memcpy(&tmem[dst], host(virt(src)), n);
        tex_dirty = 0xFF;
        return;
    }
    case 0x66: ++tex_gen; tex_dirty = 0xFF; return;                   // GXInvalidateTexAll
    case 0x63: warn_once("TMEM preload", val); break;
    }
    if ((reg >= 0x80 && reg < 0x9C) || (reg >= 0xA0 && reg < 0xBC))
        tex_dirty |= (uint8_t)(1u << ((reg & 3) + (reg >= 0xA0 ? 4 : 0)));
    if (bp_known[reg] && bp[reg] == was && !bp_acts(reg)) {
        ++st.same;
        if (!pass_same) return;
    }
    bp_known[reg] = 1;
    if (reg >= 0xE0 && reg < 0xE8) bp_tev[bp[reg] >> 23 & 1][reg - 0xE0] = bp[reg] | 1u << 24;
    if (video) {
        put<uint8_t>(VC_BP);
        put<uint32_t>(reg << 24 | bp[reg]);
    }
    if (reg == 0x52) { ++st.copies; efb_copy(bp[reg]); }
}

void xf_load(uint32_t addr, uint32_t n, const uint8_t* src) {
    if (addr >= 0x1058) return;
    if (addr + n > 0x1058) n = 0x1058 - addr;
    bool same = true;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t w = be32(src + 4 * i);
        same = same && xf_known[addr + i] && xf[addr + i] == w;
        xf[addr + i] = w;
        xf_known[addr + i] = 1;
    }
    if (same) {
        ++st.same;
        if (!pass_same) return;
    }
    if (FILE* tf = trace_file()) {
        std::fprintf(tf, "XF %04X %u:", addr, n);
        for (uint32_t i = 0; i < n && i < 16; ++i) { float fv; std::memcpy(&fv, &xf[addr + i], 4); std::fprintf(tf, " %08X(%g)", xf[addr + i], fv); }
        std::fprintf(tf, "\n");
    }
    if (video) {
        put<uint8_t>(VC_XF);
        put<uint16_t>((uint16_t)addr);
        put<uint16_t>((uint16_t)n);
        std::memcpy(grow(4 * n), &xf[addr], 4 * n);
    }
}

// parse one command at p (n bytes available); returns its length, 0 if incomplete
size_t parse(const uint8_t* p, size_t n, bool in_dl);

void call_dl(uint32_t addr, uint32_t size) {
    ++st.dls;
    TRACE("DL %08X %u\n", addr, size);
    if (!mem_ok(addr & 0x1FFFFFFF, size)) { warn_once("display list outside memory at", addr); return; }
    const uint8_t* p = host(virt(addr));
    size_t off = 0;
    run_direct = run_direct_end = nullptr;
    while (off < size) {
        size_t k = parse(p + off, size - off, true);
        if (!k) break;
        off += k;
    }
}

size_t parse(const uint8_t* p, size_t n, bool in_dl) {
    uint8_t op = p[0];
    ++st.cmds;
    switch (op) {
    case 0x00: case 0x48: case 0x44: return 1;
    case 0x08:
        if (n < 6) return 0;
        if (p[1] >= 0x30 && p[1] < 0xA0 && cp[p[1]] != be32(p + 2)) fmt_stale = 0xFF;
        cp[p[1]] = be32(p + 2);
        TRACE("CP %02X %08X\n", p[1], cp[p[1]]);
        return 6;
    case 0x10: {
        if (n < 5) return 0;
        uint32_t h = be32(p + 1), cnt = (h >> 16 & 0xF) + 1, addr = h & 0xFFFF;
        size_t len = 5 + 4 * cnt;
        if (n < len) return 0;
        xf_load(addr, cnt, p + 5);
        return len;
    }
    case 0x20: case 0x28: case 0x30: case 0x38: {       // XF load from an indexed array (A-D)
        if (n < 5) return 0;
        uint32_t d = be32(p + 1), idx = d >> 16, cnt = (d >> 12 & 15) + 1, addr = d & 0xFFF;
        int arr = 12 + (op - 0x20) / 8;
        uint32_t src = cp[0xA0 + arr] + idx * cp[0xB0 + arr];
        if (mem_ok(src & 0x1FFFFFFF, 4 * cnt)) xf_load(addr, cnt, host(virt(src)));
        return 5;
    }
    case 0x40:
        if (n < 9) return 0;
        if (in_dl) rt_log("gx: display list calls a display list");
        else call_dl(be32(p + 1), be32(p + 5));
        return 9;
    case 0x61:
        if (n < 5) return 0;
        bp_write(be32(p + 1));
        return 5;
    }
    if (op >= 0x80 && op < 0xC0) {
        if (n < 3) return 0;
        uint32_t count = (uint32_t)p[1] << 8 | p[2];
        const VtxFmt& f = fmt_now(op & 7);
        size_t len = 3 + (size_t)count * f.size;
        if (n < len) { if (!in_dl) stream_want = len; return 0; }
        ++st.draws;
        st.verts += count;
        TRACE("DRAW %02X fmt %d n %u%s\n", op & 0xF8, op & 7, count, in_dl ? " (dl)" : "");
        if (video && count) {
            if (bp[0xF4] >> 2 & 3) warn_once("Z texture (not drawn), op", bp[0xF4] >> 2 & 3);
            if (g_vperf_on) {
                const uint64_t t0 = vperf_now();
                sync_textures();
                g_vperf.tex += vperf_now() - t0;
            } else {
                sync_textures();
            }
            if (in_dl && run_cache && !run_checking && !trace_file()) {      // with the draws that follow it, unpacked before
                size_t took;
                struct { size_t size, hdr, end; uint8_t head[VTX_HEAD]; VtxBlock* b; uint32_t at, from; VtxBlock* home; uint32_t to; } was{rec.size(), draw_hdr, SIZE_MAX, {}, vtx_b, vtx_at, draw_from, draw_home, draw_to};
                if (vtx_check) {
                    if (vtx_b) ++vtx_b->refs;                  // may be gone back to
                    if (draw_end == rec.size()) { was.end = draw_end; std::memcpy(was.head, &rec[draw_hdr], VTX_HEAD); }
                }
                if (g_vperf_on) {
                    const uint64_t t0 = vperf_now();
                    took = run_draw(p, n);
                    g_vperf.vtx += vperf_now() - t0;
                } else took = run_draw(p, n);
                if (took && vtx_check && !run_checking) {      // the record: this way, and as without the cache
                    const size_t start = was.end != SIZE_MAX ? was.hdr : was.size;
                    auto whole = [&] {                 // (a kept run begins a draw where the other way goes on with one: put together)
                        const std::vector<uint8_t> in = record_inline(rec.data() + start, rec.data() + rec.size());
                        std::vector<uint8_t> out;
                        const size_t size = f.flags & VTX_SMALL ? sizeof(SVtx) : sizeof(GVtx);
                        for (size_t o = 0, last = SIZE_MAX; o < in.size();) {
                            uint32_t pieces, k;
                            std::memcpy(&pieces, &in[o + 3], 4);
                            size_t e = o + 7;
                            for (uint32_t i = 0; i < pieces; ++i) { std::memcpy(&k, &in[e], 4); e += 4 + k * size; }
                            if (last != SIZE_MAX && !std::memcmp(&out[last], &in[o], 3)) {
                                std::memcpy(&k, &out[last + 3], 4);
                                k += pieces;
                                std::memcpy(&out[last + 3], &k, 4);
                                o += 7;
                            } else last = out.size();
                            out.insert(out.end(), in.begin() + (ptrdiff_t)o, in.begin() + (ptrdiff_t)e);
                            o = e;
                        }
                        return out;
                    };
                    const std::vector<uint8_t> one = whole();
                    const Stats now = st;
                    const bool pending = submit_pending;
                    rec.resize(was.size);
                    draw_hdr = was.hdr, draw_end = was.end;
                    draw_home = was.home, draw_to = was.to;
                    if (was.end != SIZE_MAX) std::memcpy(&rec[was.hdr], was.head, VTX_HEAD);
                    if (was.b) { ++was.b->refs; vtx_drop(vtx_b); vtx_b = was.b; vtx_at = was.at; draw_from = was.from; }
                    run_checking = true;
                    for (size_t o = 0; o < took;) o += parse(p + o, took - o, true);
                    run_checking = false;
                    ++rec_checked;
                    const std::vector<uint8_t> two = whole();
                    if (one != two && ++rec_wrong <= 5) rt_log("gx: the record is not the same with a run kept: %zu bytes, %zu without", one.size(), two.size());
                    st = now, submit_pending = pending;
                }
                if (vtx_check && was.b) vtx_drop(was.b);
                if (took) { --st.draws; st.verts -= count; return took; }       // (it has counted them all)
            }
            if (!in_dl) run_why[0] += count;
            draw_open(op & 0xF8, f.flags);
            uint8_t* out = draw_room(count * (f.flags & VTX_SMALL ? sizeof(SVtx) : sizeof(GVtx)));
            if (g_vperf_on) {
                const uint64_t t0 = vperf_now();
                decode(f, p + 3, count, out);
                g_vperf.vtx += vperf_now() - t0;
            } else decode(f, p + 3, count, out);
            put<uint32_t>(count);
            draw_close(1);
            flush(false);
        }
        return len;
    }
    if (!desync) rt_log("gx: unknown command %02X: the stream is lost from here", op);
    desync = true;
    return n;
}

}  // namespace
static void submit_record(bool may_keep);
namespace {

std::vector<uint8_t> dff_bytes;                    // gx_dff: a frame's commands as they came
bool dff_on = false;

void feed(const uint8_t* b, int n) {
    if (desync) return;
    if (dff_on) dff_bytes.insert(dff_bytes.end(), b, b + n);
    const bool rest = !stream.empty();                 // without a rest: read where they are
    if (rest) {
        stream.insert(stream.end(), b, b + n);
        if (stream.size() < stream_want) return;
    }
    stream_want = 0;
    const uint8_t* p = rest ? stream.data() : b;
    const size_t len = rest ? stream.size() : (size_t)n;
    size_t off = 0;
    while (off < len) {
        gp_cmd = gp_end - len + off;
        size_t k = parse(p + off, len - off, false);
        if (!k) { --st.cmds; break; }
        off += k;
        if (gp_own && submit_pending) submit_record(false);     // a block may hold more than one frame's end
    }
    if (rest) stream.erase(stream.begin(), stream.begin() + (ptrdiff_t)std::min(off, len));
    else if (off < len) stream.assign(b + off, b + len);
}

}  // namespace

static void submit_record(bool may_keep);

// the GP's thread: takes what is there, works it off, sleeps when there is nothing
static void gp_thread() {
    GpChunk* c = gp_first;
    size_t at = 0;                                     // in it
    uint64_t done = 0;
    video_gp_thread_begins();
    for (;;) {
        // for a while it looks again by itself: to be woken costs the game's thread more than the look costs this one
        for (int k = 0; gp_fast && k < 20 && gp_pushed.load() == done; ++k) std::this_thread::sleep_for(std::chrono::microseconds(100));
        if (gp_pushed.load() == done) {
            // what the game wrote just before it could see this is here a moment later; and it is asked for now and then
            gp_sleeping.store(true);
            std::this_thread::sleep_for(std::chrono::microseconds(100));
            std::unique_lock<std::mutex> lk(gp_mx);
            while (!gp_cv.wait_for(lk, std::chrono::milliseconds(5), [&] { return gp_pushed.load() != done; })) {}
            gp_sleeping.store(false);
        }
        // the game writes in small pieces: a moment's sleep gathers them, where looking all the time
        // would keep a processor busy for nothing
        if (gp_pushed.load() - done < 4096) std::this_thread::sleep_for(std::chrono::microseconds(100));
        static const int jitter = std::getenv("WIIKIT_GPJITTER") ? std::atoi(std::getenv("WIIKIT_GPJITTER")) : 0;
        if (jitter) {                                  // tests: sometimes late, by up to so many microseconds
            static uint32_t r = 12345;
            r = r * 1664525 + 1013904223;
            if ((r >> 16) % 4 == 0) std::this_thread::sleep_for(std::chrono::microseconds((r >> 8) % (uint32_t)jitter));
        }
        // what is there now, in pieces: the game sees how far the GP is
        for (const uint64_t to = gp_pushed.load(); done < to;) {
            if (at == GP_CHUNK) {
                GpChunk* const next = c->next.load(std::memory_order_acquire);
                GpChunk* top = gp_spare.load(std::memory_order_relaxed);
                do c->next.store(top, std::memory_order_relaxed);
                while (!gp_spare.compare_exchange_weak(top, c, std::memory_order_release, std::memory_order_relaxed));
                c = next;
                at = 0;
            }
            const size_t n = (size_t)std::min<uint64_t>({to - done, GP_CHUNK - at, 16384});
            if (gp_now.size() > 1) gp_now.erase(gp_now.begin(), gp_now.end() - 1);          // a command may have begun before this piece
            for (size_t k = at >> 10; k << 10 < at + n; ++k)
                gp_now.push_back({done - at + (k << 10), std::chrono::steady_clock::time_point(std::chrono::steady_clock::duration(c->mark[k].load(std::memory_order_relaxed)))});
            gp_end = done + n;
            feed(c->b + at, (int)n);
            submit_record(false);
            at += n;
            done += n;
            gp_done.store(done);
        }
        if (gp_watched.load() && gp_pushed.load() == done) hw_run_locked([] { os_raise(); });   // perhaps at the breakpoint now
    }
}

// The game's side, before it touches what is the GP thread's: all that was written has been worked off.
static void gp_drain() {
    if (!gp_own) return;
    while (gp_done.load() != gp_pushed.load()) {
        if (t_ppc && g_ppc_pending.load(std::memory_order_relaxed)) ppc_poll(*t_ppc);
        std::this_thread::sleep_for(std::chrono::microseconds(20));
    }
}

void gx_trace_next_frame() { trace_next = true; trace_maybe = true; }

// The EFB as the CPU reads it: 0xC8000000 | y << 12 | x << 2, bit 22 for Z
// (GXPeekARGB, GXPeekZ; a game reads the picture's brightness so). The
// record so far is handed over, and the renderer reads the EFB back once it
// has drawn it; peeks read that copy until anything more is recorded.
uint32_t gx_efb_peek(uint32_t a) {
    static std::mutex mx;
    static std::vector<uint32_t> argb, z;
    static uint64_t at = UINT64_MAX;
    std::lock_guard<std::mutex> lk(mx);
    gp_drain();
    ++st.peeks;
    if (at != rec_total) {
        ++st.readbacks;
        hw_run_locked([] { if (!rec.empty()) submit_pending = true; });
        submit_record(false);
        if (!video_efb_read(argb, z)) return 0;
        at = rec_total;
    }
    uint32_t x = a >> 2 & 0x3FF, y = a >> 12 & 0x3FF;
    if (x >= 640 || y >= 528) return 0;
    return (a & 0x400000u ? z : argb)[y * 640 + x];
}

// An EFB copy's pixels in RAM, in its texture format (GX's tiles), from the
// renderer's copy (RGBA as a texture unit reads it: the intensity formats
// in R, their alpha in A). The renderer keeps copies on the host GPU and
// leaves RAM alone; a game that reads a copy on the CPU (to compress it, to
// save it) gets its bytes when the port asks, where the game reads them.
static void encode_tex(uint32_t fmt, int w, int h, const uint8_t* rgba, uint8_t* out) {
    static const int bw[] = {8, 8, 8, 4, 4, 4, 4}, bh[] = {8, 4, 4, 4, 4, 4, 4};
    int tw = bw[fmt], th = bh[fmt];
    auto px = [&](int x, int y) -> const uint8_t* {
        static const uint8_t none[4] = {0, 0, 0, 0};
        return x < w && y < h ? rgba + ((size_t)y * w + x) * 4 : none;
    };
    uint8_t* o = out;
    for (int by = 0; by < h; by += th)
        for (int bx = 0; bx < w; bx += tw) {
            if (fmt == 6) {                                  // RGBA8: AR pairs, then GB pairs
                for (int i = 0; i < 16; ++i) { const uint8_t* c = px(bx + i % 4, by + i / 4); o[2 * i] = c[3]; o[2 * i + 1] = c[0]; }
                for (int i = 0; i < 16; ++i) { const uint8_t* c = px(bx + i % 4, by + i / 4); o[32 + 2 * i] = c[1]; o[33 + 2 * i] = c[2]; }
                o += 64;
                continue;
            }
            for (int y = 0; y < th; ++y)
                for (int x = 0; x < tw; ++x) {
                    const uint8_t* c = px(bx + x, by + y);
                    switch (fmt) {
                    case 0:                                  // I4
                        if (x & 1) *o++ |= c[0] >> 4; else *o = (uint8_t)(c[0] & 0xF0);
                        break;
                    case 1: *o++ = c[0]; break;              // I8
                    case 2: *o++ = (uint8_t)((c[3] & 0xF0) | c[0] >> 4); break;   // IA4
                    case 3: *o++ = c[3]; *o++ = c[0]; break; // IA8
                    case 4: {                                // RGB565
                        uint16_t v = (uint16_t)((c[0] >> 3) << 11 | (c[1] >> 2) << 5 | c[2] >> 3);
                        *o++ = (uint8_t)(v >> 8); *o++ = (uint8_t)v;
                        break;
                    }
                    case 5: {                                // RGB5A3
                        uint16_t v = c[3] >= 0xE0 ? (uint16_t)(0x8000 | (c[0] >> 3) << 10 | (c[1] >> 3) << 5 | c[2] >> 3)
                                                  : (uint16_t)((c[3] >> 5) << 12 | (c[0] >> 4) << 8 | (c[1] >> 4) << 4 | c[2] >> 4);
                        *o++ = (uint8_t)(v >> 8); *o++ = (uint8_t)v;
                        break;
                    }
                    }
                }
        }
}

bool gx_copy_to_ram(uint32_t addr) {
    gp_drain();
    CopyRec rec_copy;
    bool known = false;
    hw_run_locked([&] {
        auto c = copies.find(addr);
        if (c != copies.end()) { rec_copy = c->second; known = true; }
        if (!rec.empty()) submit_pending = true;
    });
    if (!known || rec_copy.fmt > 6) return false;
    submit_record(false);
    std::vector<uint8_t> rgba;
    if (!video_copy_read(addr, rec_copy.w, rec_copy.h, rgba)) return false;
    std::vector<uint8_t> out(rec_copy.size);
    encode_tex(rec_copy.fmt, rec_copy.w, rec_copy.h, rgba.data(), out.data());
    hw_run_locked([&] {
        std::memcpy(host(virt(addr)), out.data(), out.size());
        auto c = copies.find(addr);                          // the GPU's copy still stands for these bytes
        if (c != copies.end()) { c->second.hash = hash_mem(host(virt(addr)), c->second.size); c->second.gen = tex_gen; c->second.good = true; }
    });
    return true;
}

// ---- snapshots (snap.h) ----
bool gx_snap_ready(std::string& why) {
    gp_drain();
    if (held.empty() && !desync) return true;
    why = "a picture is being made";
    return false;
}
// What the console would have in RAM by now: the copies whose place has not been written since.
std::function<void(std::vector<SnapCopy>&)> gx_snap_ask(bool game) {
    struct One { uint32_t addr; CopyRec c; };
    std::vector<One> all;
    static const bool any = std::getenv("WIIKIT_SNAPGONE") != nullptr;        // tests: those of freed memory too, as before
    hw_run_locked([&] {
        std::lock_guard<std::mutex> lk(alive_mx);
        for (auto& [addr, c] : copies)
            if ((any || alive.count(addr)) && c.fmt <= 6 && mem_ok(addr, c.size) && hash_mem(host(virt(addr)), c.size) == c.hash) all.push_back({addr, c});
        if (!rec.empty()) submit_pending = true;
    });
    submit_record(false);
    std::sort(all.begin(), all.end(), [](const One& a, const One& b) { return a.c.made < b.c.made; });
    static const bool say = std::getenv("WIIKIT_SNAPTELL") != nullptr;          // tests: which pictures go into the memory
    if (say) for (const One& o : all) rt_log("snap: picture %08X..%08X, %dx%d, format %u, copy %llu of %llu", virt(o.addr), virt(o.addr) + (uint32_t)o.c.size, o.c.w, o.c.h, (unsigned)o.c.fmt, (unsigned long long)o.c.made, (unsigned long long)st.copies);
    auto read = std::make_shared<VideoCopies>();
    for (const One& o : all) read->all.push_back({o.addr, o.c.w, o.c.h, {}});
    if (!video_copies_ask(read)) return [](std::vector<SnapCopy>&) {};
    return [all, read, game](std::vector<SnapCopy>& out) {
        video_copies_wait(*read, game);
        for (size_t i = 0; i < all.size(); ++i) {
            const One& o = all[i];
            out.push_back({o.addr, std::vector<uint8_t>(o.c.size)});
            encode_tex(o.c.fmt, o.c.w, o.c.h, read->all[i].rgba.data(), out.back().bytes.data());
        }
    };
}
void gx_snap_copies(std::vector<SnapCopy>& out) { gx_snap_ask(true)(out); }
// The game has freed the memory at a, or got it from its heap: what was copied there before is no more. end 0: not known, then it
// is the copies that lie one right behind the other from there (a picture and its smaller ones).
int gx_gone(uint32_t a, uint32_t end) {
    a &= 0x1FFFFFFF;
    end &= 0x1FFFFFFF;
    std::lock_guard<std::mutex> lk(alive_mx);
    int n = 0;
    auto it = alive.lower_bound(a);
    if (it != alive.begin() && std::prev(it)->second > a) --it;
    for (uint32_t to = a; it != alive.end() && (end ? it->first < end : it->first <= to); ++n) { to = std::max(to, it->second); it = alive.erase(it); }
    return n;
}
// the lock is held; the renderer gets the whole state anew
void gx_snap(Snap& s) {
    // A picture handed over and not finished yet: its end would come after the snapshot, and the game loaded from it would wait for
    // that for ever. So the snapshot has it as finished; and the ends still to come from before a load are not the new game's.
    static const bool lose = std::getenv("WIIKIT_DONELOST") != nullptr;       // tests: as before this was looked after
    uint16_t ctrl = (uint16_t)(pe_ctrl | (!lose && !s.in && done_asked - done_reached > done_old ? 8 : 0));
    s(pi_base, pi_end, pi_wptr, cp_reg16, ctrl, pe_token, cp, bp, bp_mask, bp_tev, bp_known, xf, xf_known);
    if (ctrl != pe_ctrl && !s.in) rt_log("gx: the snapshot keeps the end of a picture that is still being drawn");
    s.bytes(stream);
    uint64_t want = stream_want;
    s(want);
    s.bytes(tmem);
    if (!s.in) return;
    pe_ctrl = ctrl;
    done_old = lose ? 0 : done_asked - done_reached - done_in_rec;            // the record's own are dropped with it
    done_reached += done_in_rec;
    done_in_rec = 0;
    stream_want = (size_t)want;
    tmem.resize(1 << 20);
    held.clear();
    desync = false;
    fmt_stale = tex_dirty = 0xFF;
    ++tex_gen;                                     // every texture's bytes are looked at again
    copies.clear();                                // their pictures are in RAM now
    { std::lock_guard<std::mutex> lk(alive_mx); alive.clear(); }
    std::memset(map_bound, 0, sizeof map_bound);
    std::memset(map_entry, 0, sizeof map_entry);
    for (auto& [k, r] : runs) if (r.data) run_drop(r);
    runs.clear();
    run_direct = run_direct_end = nullptr;
    gp_watched.store(cp_reg16[1] & 2);
    rec.clear();
    rec_frames = 0;
    draw_hdr = 0;
    draw_end = SIZE_MAX;
    ++rec_total;
    if (!video) return;
    auto bp_put = [](uint32_t reg, uint32_t v) { put<uint8_t>(VC_BP); put<uint32_t>(reg << 24 | (v & 0xFFFFFF)); };
    for (uint32_t r = 0; r < 256; ++r) if (bp_known[r] && !bp_acts(r) && !(r >= 0xE0 && r < 0xE8)) bp_put(r, bp[r]);
    for (auto& set : bp_tev) for (uint32_t i = 0; i < 8; ++i) if (set[i]) bp_put(0xE0 + i, set[i]);
    for (uint32_t a = 0; a < 0x1058;) {
        if (!xf_known[a]) { ++a; continue; }
        uint32_t n = 0;
        while (n < 16 && a + n < 0x1058 && xf_known[a + n]) ++n;
        put<uint8_t>(VC_XF);
        put<uint16_t>((uint16_t)a);
        put<uint16_t>((uint16_t)n);
        std::memcpy(grow(4 * n), &xf[a], 4 * n);
        a += n;
    }
    submit_pending = true;
}

// ---- one frame for Dolphin's FIFO player, as a reference (WIIKIT_SET "S:dff=FILE"); the format is
// Core/FifoPlayer/FifoDataFile.cpp's, version 6. Called at each frame's end: the first time after it was asked for keeps the state,
// the second writes that frame, with all of memory as it is then and the EFB copies of before in it.
void gx_dff(const std::string& ask) {
    static std::string path;
    static struct Before { uint32_t bp[256], cp[256], xf[0x1058], tev[2][8]; std::vector<uint8_t> tmem; } b;
    static std::vector<SnapCopy> had;
    if (!ask.empty()) { path = ask; return; }
    std::string why;
    if (path.empty() || !gx_snap_ready(why)) return;
    if (!dff_on) {
        had.clear();
        gx_snap_copies(had);
        hw_run_locked([&] {
            std::memcpy(b.bp, bp, sizeof b.bp); std::memcpy(b.cp, cp, sizeof b.cp); std::memcpy(b.xf, xf, sizeof b.xf); std::memcpy(b.tev, bp_tev, sizeof b.tev);
            b.tmem = tmem;
            dff_bytes.clear();
            for (auto& set : bp_tev) for (uint32_t i = 0; i < 8; ++i) if (set[i])       // both sets of colours: the file holds one
                for (uint32_t w = (0xE0 + i) << 24 | (set[i] & 0xFFFFFF), k = 0; k < 5; ++k) dff_bytes.push_back(k ? (uint8_t)(w >> (32 - 8 * k)) : 0x61);
            dff_bytes.insert(dff_bytes.end(), stream.begin(), stream.end());
            dff_on = true;
        });
        return;
    }
    hw_run_locked([&] {
        dff_on = false;
        FILE* f = std::fopen(path.c_str(), "wb");
        if (!f) { rt_log("gx: cannot write %s", path.c_str()); path.clear(); return; }
        std::vector<uint8_t> m1(host(0x80000000u), host(0x80000000u) + 0x01800000u), m2(host(0x90000000u), host(0x90000000u) + 0x04000000u);
        for (const SnapCopy& k : had) {
            auto& m = k.addr < 0x01800000u ? m1 : m2;
            const size_t at = k.addr < 0x01800000u ? k.addr : k.addr - 0x10000000u;
            if (at + k.bytes.size() <= m.size()) std::memcpy(&m[at], k.bytes.data(), k.bytes.size());
        }
        std::vector<uint8_t> head;
        auto u32 = [&](uint32_t v) { for (int i = 0; i < 4; ++i) head.push_back((uint8_t)(v >> (8 * i))); };
        auto u64 = [&](uint64_t v) { u32((uint32_t)v); u32((uint32_t)(v >> 32)); };
        const uint64_t frames = 128, abp = frames + 64, acp = abp + 1024, axf = acp + 1024, areg = axf + 4 * 4096, atex = areg + 4 * 88, afifo = atex + (1 << 20),
                       aupd = afifo + dff_bytes.size(), am1 = aupd + 48, am2 = am1 + m1.size();
        u32(0x0d01f1f0); u32(6); u32(1);
        u64(abp); u32(256); u64(acp); u32(256); u64(axf); u32(4096); u64(areg); u32(88); u64(frames); u32(1);
        u32(1);                                                                          // a Wii's
        u64(atex); u32(1 << 20); u32((uint32_t)m1.size()); u32((uint32_t)m2.size());
        head.resize(128);
        u64(afifo); u32((uint32_t)dff_bytes.size()); u32(pi_base & 0x1FFFFFFF); u32(pi_end & 0x1FFFFFFF); u64(aupd); u32(2);
        head.resize(192);
        std::fwrite(head.data(), 1, head.size(), f);
        std::fwrite(b.bp, 4, 256, f); std::fwrite(b.cp, 4, 256, f); std::fwrite(b.xf, 4, 4096, f); std::fwrite(b.xf + 0x1000, 4, 88, f);
        b.tmem.resize(1 << 20);
        std::fwrite(b.tmem.data(), 1, b.tmem.size(), f);
        std::fwrite(dff_bytes.data(), 1, dff_bytes.size(), f);
        head.clear();
        u32(0); u32(0); u64(am1); u32((uint32_t)m1.size()); u32(1);
        u32(0); u32(0x10000000); u64(am2); u32((uint32_t)m2.size()); u32(1);
        std::fwrite(head.data(), 1, head.size(), f);
        std::fwrite(m1.data(), 1, m1.size(), f);
        std::fwrite(m2.data(), 1, m2.size(), f);
        std::fclose(f);
        rt_log("gx: frame %llu for Dolphin's FIFO player: %s, %zu bytes of commands, %zu copies, ring %08X-%08X", (unsigned long long)st.frames, path.c_str(), dff_bytes.size(), had.size(), pi_base, pi_end);
        path.clear();
    });
}

void gx_init() {
    video = video_enabled();
    g_efb_peek = gx_efb_peek;
    if (gp_own) { std::thread(gp_thread).detach(); rt_log("gx: the drawing commands are worked off by a thread of their own"); }
}

// While the renderer is behind, the game's thread waits here; the console's
// CPU never waits for its GP, and would take its interrupts meanwhile: the
// AI's, which start each audio frame's mix, above all. So does this wait.
// A handler may switch guest threads, and another thread may hand the
// record over in the meantime.
void gx_draw_done_reached() {
    static const int late = std::getenv("WIIKIT_DONELATE") ? std::atoi(std::getenv("WIIKIT_DONELATE")) : 0;      // tests: so many ms late
    if (late) std::this_thread::sleep_for(std::chrono::milliseconds(late));
    hw_run_locked([] {                              // counted under the lock a snapshot holds: it has either the count or the mark
        ++done_reached;
        if (done_old) { --done_old; return; }
        if (pe_ctrl & 4) ++pe_both;
        pe_ctrl |= 8;
        ++st.done;
        os_raise();
    });
}

// With interrupts off the hand-over does not wait: none could be taken
// meanwhile. The Last Story moves its FIFO breakpoint in a VI callback, and
// the frame held behind it ends there; a wait for the renderer in that
// handler left the AI unmixed for up to a frame. The record is kept and
// handed over at the next point where interrupts are on (ppc_poll, told by
// os_raise). A read-back (an EFB peek, a copy into RAM) needs its record
// handed over first, whatever the interrupts: it waits (may_keep false).
static void submit_record(bool may_keep) {
    if (!submit_pending) return;
    submit_pending = false;
    bool can_wait = !may_keep || !t_ppc || (t_ppc->msr & 0x8000u);
    while (!rec.empty()) {
        int frames = rec_frames;
        if (video_submit(rec, frames, can_wait ? 1 : 0, gp_own && frames ? &gp_frame_at : nullptr)) { done_in_rec = 0; rec_frames = 0; draw_end = SIZE_MAX; break; }
        if (!can_wait) { submit_pending = true; os_raise(); break; }
        if (t_ppc && g_ppc_pending.load(std::memory_order_relaxed)) ppc_poll(*t_ppc);
    }
}

void gx_submit_pending() {
    if (!gp_own) { submit_record(true); return; }
    // the game far ahead of the GP: on the console its FIFO is full and it waits, taking its interrupts
    const uint32_t from = pi_base & 0x1FFFFFFFu, to = pi_end & 0x1FFFFFFFu;
    const uint32_t most = to > from && to - from >= 65536 && to - from < (2u << 20) ? (to - from) / 4 * 3 : 384u << 10;
    if (gp_pending() < most || !t_ppc || !(t_ppc->msr & 0x8000u)) return;
    static bool waiting = false;                       // (ppc_poll comes through here as well)
    if (waiting) return;
    waiting = true;
    const auto t0 = std::chrono::steady_clock::now();
    while (gp_pending() >= most) {
        if (g_ppc_pending.load(std::memory_order_relaxed)) ppc_poll(*t_ppc);
        std::this_thread::sleep_for(std::chrono::microseconds(50));
    }
    waiting = false;
    if (g_vperf_on) g_vperf.wait += (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
}

// The write-gather pipe: CPU stores to 0xCC008000 collect in a 32-byte
// buffer, and reach the FIFO in memory as 32-byte bursts, as on the console
// (the SDK's GXFlush pads the last one out). The stores themselves take no
// lock (hw.cpp); a burst does. The PI's pointers are physical addresses of
// either memory (MEM2 from 0x10000000: games record display lists there), with
// the write pointer's wrap flag in bit 29. The pointer wraps when it reaches
// the end, not when it is past it: GXRedirectWriteGatherPipe sets base 0, end
// 0x04000000 and points the pipe at a buffer that may lie in MEM2, above it.
constexpr uint32_t PI_ADDR = 0x1FFFFFFFu, PI_WRAP = 0x20000000u;

// The GP reads what is held up to the breakpoint, or all of it once the
// breakpoint is moved or cleared; nothing while its reading is disabled
// (the SDK disables it while it moves the breakpoint).
static void gp_run() {
    if (!(cp_reg16[1] & 1)) return;
    size_t k = 0;
    while (k < held.size() && !(bp_enabled() && held[k].addr == bp_addr())) {
        if (gp_own) gp_push(held[k].b); else feed(held[k].b, 32);
        ++k;
    }
    held.erase(held.begin(), held.begin() + (ptrdiff_t)k);
}

// A burst without the hardware's lock: 0: not this one (gx_pipe_burst, with it); 2: a KB is full, time to look how far the
// GP is behind. Only the guest thread that has the baton writes the pointers, the control registers and `held`; the others
// only read them, to see whether the breakpoint is reached. So a burst at the breakpoint, or up to it, takes the lock.
int gx_pipe_fast(const uint8_t* b) {
    const uint32_t was = pi_wptr, at = was & PI_ADDR;
    if (!gp_own || !gp_fast || (at & 31) || (pi_end & 31)) return 0;
    const uint32_t to = pi_end && at + 32 == (pi_end & PI_ADDR) ? (pi_base & PI_ADDR) | PI_WRAP : (was & PI_WRAP) | (at + 32);
    const bool link = linked();
    if (link && (!held.empty() || (bp_enabled() && (at == bp_addr() || (to & PI_ADDR) == bp_addr())))) return 0;
    std::memcpy(host(virt(at)), b, 32);
    if (link) gp_push(b);
    __atomic_store_n(&pi_wptr, to, __ATOMIC_RELEASE);
    return link && !(gp_tail_at & 1023) ? 2 : 1;
}

void gx_pipe_burst(const uint8_t* b, int n) {
    uint32_t at = pi_wptr_addr();
    if (n == 32 && !(at & 31) && !(pi_end & 31)) {     // always, but for a pointer set by hand: the end is reached by whole bursts
        std::memcpy(host(virt(at)), b, 32);
        if (pi_end && at + 32 == (pi_end & PI_ADDR)) pi_wptr = (pi_base & PI_ADDR) | PI_WRAP;
        else pi_wptr = (pi_wptr & PI_WRAP) | (at + 32);
    } else for (int i = 0; i < n; ++i) {
        uint32_t a = pi_wptr & PI_ADDR;
        *host(virt(a)) = b[i];
        ++a;
        if (pi_end && a == (pi_end & PI_ADDR)) pi_wptr = (pi_base & PI_ADDR) | PI_WRAP;
        else pi_wptr = (pi_wptr & PI_WRAP) | a;
    }
    if (!linked()) return;
    if (held.empty() && !(bp_enabled() && at == bp_addr())) { if (gp_own) gp_push(b); else feed(b, n); return; }
    Burst h{at, {}};
    std::memcpy(h.b, b, 32);
    held.push_back(h);
    if (cp_overflow()) {
        static bool told = false;
        if (!told) { told = true; rt_log("gx: the FIFO filled up behind a breakpoint (%u bytes held): the writer waits", held_bytes()); }
    }
    if (bp_reached() || cp_overflow()) os_raise();   // the GP has come to the breakpoint, or the FIFO is full
}

uint32_t gx_pi_fifo_read(uint32_t off) {
    return off == 0x0C ? pi_base : off == 0x10 ? pi_end : pi_wptr;
}
// The PI keeps its FIFO pointers in 32-byte units, as the pipe writes: the
// SDK's FIFO end is base + size - 4, and the pipe wraps at the burst that
// would reach it, never in the middle of one.
void gx_pi_fifo_write(uint32_t off, uint32_t v) {
    if (off == 0x0C) pi_base = v & ~0x1Fu;
    else if (off == 0x10) pi_end = v & ~0x1Fu;
    else if (off == 0x14) pi_wptr = v & ~0x1Fu;
}

uint32_t gx_cp_read(uint32_t off, int size) {
    auto r16 = [](uint32_t o) -> uint16_t {
        uint32_t wp = pi_wptr & PI_ADDR;
        switch (o) {
        case 0x00:                                       // overflow, underflow, GP read idle, command idle, breakpoint
            return (uint16_t)((cp_overflow() ? 1 : 0) | (cp_underflow() ? 2 : 0) | (gp_pending() ? 0 : 0x0C) | (bp_reached() ? 0x10 : 0));
        case 0x30: return (uint16_t)(held.size() * 32 + gp_pending());  // read-write distance: what is held
        case 0x32: return (uint16_t)((held.size() * 32 + gp_pending()) >> 16);
        case 0x34: return (uint16_t)wp;                  // write pointer
        case 0x36: return (uint16_t)(wp >> 16);
        case 0x38: return (uint16_t)gp_rptr();           // read pointer
        case 0x3A: return (uint16_t)(gp_rptr() >> 16);
        }
        return o / 2 < 0x40 ? cp_reg16[o / 2] : 0;
    };
    if (size == 4) return (uint32_t)r16(off) << 16 | r16(off + 2);
    return r16(off & ~1u);
}

void gx_cp_write(uint32_t off, uint32_t v, int size) {
    if (size == 4) {
        gx_cp_write(off, v >> 16, 2);
        gx_cp_write(off + 2, v & 0xFFFF, 2);
        return;
    }
    if (off / 2 < 0x40) cp_reg16[off / 2] = (uint16_t)v;
    if (off == 0x02) gp_watched.store(v & 2);
    if (off == 0x02 || off == 0x3C || off == 0x3E) {    // control, the breakpoint: the GP may move on
        if (!held.empty()) gp_run();
        os_raise();
    }
}

uint32_t gx_pe_read(uint32_t off, int) {
    // Only the two enables read back: the flags of a token and of the draw done are for writing (1 clears one).
    // The SDK's token handler reads this, sets its own flag and writes it back; read as they are, a draw done
    // that came meanwhile was cleared with it, and the game waited for it for ever (the GP on its own thread).
    static const bool old = std::getenv("WIIKIT_PEOLD") != nullptr;
    if (off == 0x0A) return old ? pe_ctrl : pe_ctrl & 3u;
    if (off == 0x0E) return pe_token;
    return 0;
}

void gx_pe_write(uint32_t off, uint32_t v, int) {
    if (off == 0x0A) {
        uint16_t clear = (uint16_t)(v & 0xC);            // status bits: write 1 to clear
        if (clear == 0xC && (pe_ctrl & 0xC) == 0xC) ++pe_lost;
        pe_ctrl = (uint16_t)((v & 3) | (pe_ctrl & 0xC & ~clear));
    }
}

uint32_t gx_irq() {
    uint32_t c = 0;
    if ((pe_ctrl & 4) && (pe_ctrl & 1)) c |= 0x200;      // PE token
    if ((pe_ctrl & 8) && (pe_ctrl & 2)) c |= 0x400;      // PE finish
    if (bp_reached() && (cp_reg16[1] & 0x20)) c |= 0x800;   // CP breakpoint
    if ((cp_reg16[1] & 0x04) && cp_overflow()) c |= 0x800;   // CP overflow: the FIFO is full
    if ((cp_reg16[1] & 0x08) && cp_underflow()) c |= 0x800;  // CP underflow: drained again
    return c;
}

// From VI's retrace, the hardware lock held: no frame for five seconds although the game had begun. What
// the GP and the game's threads wait for goes to the log, once a stop.
void gx_watch() {
    static uint64_t seen = 0;
    static int still = 0;
    if (st.frames != seen) { seen = st.frames; still = 0; return; }
    if (seen < 30 || os_paused() || ++still != 300) return;
    slow_freeze();
    rt_log("gx: no frame for 5 s after frame %llu: not read %u, held %zu, FIFO %08X-%08X at %08X, breakpoint %08X, CP control %04X, PE %04X token %04X; "
           "%llu tokens, %llu run over, %llu waited for; %llu draw-done; interrupts waiting %03X", (unsigned long long)seen, gp_pending(), held.size(), pi_base, pi_end, pi_wptr,
           bp_addr(), cp_reg16[1], pe_ctrl, pe_token, (unsigned long long)gp_tokens, (unsigned long long)gp_over, (unsigned long long)gp_token_waits, (unsigned long long)st.done, gx_irq());
    auto word = [](uint32_t a) -> uint32_t { return (a >= 0x80000000u && a < 0x81800000u) || (a >= 0x90000000u && a < 0x94000000u) ? be32(host(a)) : 0; };
    uint32_t t = word(0x800000DCu);                    // the SDK's list of threads
    for (int i = 0; t && i < 40; ++i, t = word(t + 0x2FC)) {
        std::string s;
        uint32_t sp = word(t + 4);
        for (int k = 0; sp && k < 8; ++k) { sp = word(sp); if (uint32_t lr = word(sp + 4)) s += " < " + rt_name(lr); }
        rt_log("gx:   thread %08X state %u priority %u waits at %08X:%s", t, word(t + 0x2C8) >> 16, word(t + 0x2D0), word(t + 0x2DC), s.c_str());
    }
}

void gx_work(uint64_t (&n)[8]) {
    n[0] = st.draws; n[1] = st.verts; n[2] = st.dls; n[3] = st.copies; n[4] = st.uploads; n[5] = st.frames; n[6] = st.same; n[7] = st.hashed;
}

void gx_report() {
    if (gp_own) rt_log("gx: %llu tokens, %llu of them waited for the one before, %llu ran over it; %llu times a token and a draw done together, %llu times one cleared the other", (unsigned long long)gp_tokens,
                       (unsigned long long)gp_token_waits, (unsigned long long)gp_over, (unsigned long long)pe_both, (unsigned long long)pe_lost);
    if (tex_check) rt_log("gx: %llu times a known texture was looked at, %llu changed, %llu judged wrong", (unsigned long long)tex_checked,
                          (unsigned long long)tex_changed, (unsigned long long)tex_wrong);
    if (vtx_check) rt_log("gx: %llu small vertices checked, %llu wrong", (unsigned long long)vtx_checked, (unsigned long long)vtx_wrong);
    if (run_cache) rt_log("gx: runs of draws put in again without unpacking: %llu, %.1f%% of the vertices; %llu unpacked to keep, %llu found changed; "
                          "%zu kept, %.1f MB%s", (unsigned long long)run_hits, 100.0 * (double)run_verts / (double)std::max<uint64_t>(1, st.verts),
                          (unsigned long long)run_made, (unsigned long long)run_changed, runs.size(), (double)run_bytes / 1048576,
                          vtx_check ? (("; checked " + std::to_string(run_checked) + ", wrong " + std::to_string(run_wrong) + "; records compared " + std::to_string(rec_checked) + ", different " + std::to_string(rec_wrong)).c_str()) : "");
    if (run_cache) rt_log("gx: vertices unpacked each time: %llu sent without a list, %llu seen for the first time, %llu in short runs, %llu from all over an array, %llu while left alone",
                          (unsigned long long)run_why[0], (unsigned long long)run_why[1], (unsigned long long)run_why[2], (unsigned long long)run_why[3], (unsigned long long)run_why[4]);
    if (run_homes) rt_log("gx: blocks they lie in: %u, all made again %llu times", homes, (unsigned long long)run_moved);
    if (run_poked) rt_log("gx: a byte altered on purpose %llu times, not noticed %llu times", (unsigned long long)run_poked, (unsigned long long)run_missed);
    rt_log("gx: %llu commands, %llu draws (%llu vertices), %llu display lists, %llu EFB copies "
           "(%llu frames), %llu draw-done, %llu texture uploads, %llu EFB peeks (%llu read-backs)",
           (unsigned long long)st.cmds, (unsigned long long)st.draws, (unsigned long long)st.verts,
           (unsigned long long)st.dls, (unsigned long long)st.copies, (unsigned long long)st.frames,
           (unsigned long long)st.done, (unsigned long long)st.uploads, (unsigned long long)st.peeks,
           (unsigned long long)st.readbacks);
    rt_log("gx: textures held at the end: %zu, %.0f MB (at most %.0f), given back %llu", tcache.size(), (double)tex_bytes / 1048576, (double)tex_most / 1048576, (unsigned long long)tex_dropped);
}
