// wiikit runtime — what the GX command processor (gx.cpp, guest threads) hands the
// renderer (video.cpp, the host's main thread).
//
// The command processor runs where the game writes the FIFO, and does there
// everything that reads guest memory: vertices are decoded through the vertex
// descriptor and the arrays into one fixed layout (GVtx), XF matrices are
// loaded from indexed arrays, textures are decoded to RGBA through TMEM's
// palettes. What it records reads no guest memory any more: the renderer can
// run behind the game on its own thread, and the game may reuse its buffers
// as soon as it believes the GP has consumed them, as on the console.
//
// The record is a byte stream of commands:
//   BP      u32 (reg << 24 | value): a BP register after its mask
//   XF      u16 addr, u16 n, n x u32
//   DRAW    u8 primitive (0x80..0xB8), u8 flags (VTX_*), u32 pieces, u32 block,
//           u32 offset, pieces x u32 count: the pieces' vertices lie one after
//           another at that place in a VtxBlock, from a multiple of a vertex's size on
//   TEXUP   u8 map, u32 id, u16 w, u16 h, u8 levels, u32 block, u32 offset: the RGBA8 pixels of every level, one after
//           another, at that place in a VtxBlock (from a multiple of 64)
//   TEXBIND u8 map, u32 id
//   TEXEFB  u8 map, u32 address: the EFB copy made to that address
//   FRAME   (an XFB copy was recorded: one frame)
//   DRAWDONE (the game asked to know when the GP has drawn everything so
//            far: the renderer, reaching it, raises PE's finish interrupt)
#pragma once
#include <condition_variable>
#include <mutex>
#include <chrono>
#include <utility>
#include <new>
#include <memory>
#include <cstring>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

struct GVtx {
    float pos[3];
    float nrm[3], bin[3], tan[3];
    float tc[8][2];
    uint8_t col[2][4];
    uint8_t mtx[12];                 // position matrix index, then TEX0..TEX7 matrix indices
};
static_assert(sizeof(GVtx) == 132, "GVtx layout");

// What nearly every vertex has, and no more: no binormal or tangent, no
// texture coordinate past the second (those read as 0, as in a GVtx).
// A draw is of one kind or the other (VTX_SMALL).
struct SVtx {
    float pos[3];
    uint8_t mtx[12];
    uint8_t col[2][4];
    float nrm[3];
    float tc[2][2];
};
static_assert(sizeof(SVtx) == 60, "SVtx layout");
static inline void vtx_widen(const void* small, GVtx& g) {
    SVtx s;
    std::memcpy(&s, small, sizeof s);
    std::memset(&g, 0, sizeof g);
    std::memcpy(g.pos, s.pos, sizeof s.pos);
    std::memcpy(g.nrm, s.nrm, sizeof s.nrm);
    std::memcpy(g.tc, s.tc, sizeof s.tc);
    std::memcpy(g.col, s.col, sizeof s.col);
    std::memcpy(g.mtx, s.mtx, sizeof s.mtx);
}

// A record's bytes: a std::vector that does not clear what is about to be written.
template <class T> struct RawAlloc : std::allocator<T> {
    template <class U> struct rebind { using other = RawAlloc<U>; };
    RawAlloc() = default;
    template <class U> RawAlloc(const RawAlloc<U>&) {}
    template <class U> void construct(U* p) noexcept { ::new ((void*)p) U; }
    template <class U, class... A> void construct(U* p, A&&... a) { ::new ((void*)p) U(std::forward<A>(a)...); }
};
// The vertices, apart from the record: the parser writes them where they stay.
// With Vulkan a block is memory the graphics chip reads (vkgl.cpp); with
// OpenGL it is plain, and the renderer copies each draw into its ring. A block
// goes on being filled by the next record; it is written anew when no record
// holds it any more and the chip is done with it.
struct VtxBlock {
    uint8_t* p = nullptr;
    uint32_t size = 0, id = 0;
    std::atomic<int> refs{0};
    uint64_t tag = 0;                // the renderer's: when it was let go
    uint64_t buffer = 0, memory = 0; // the renderer's: what it is for the chip
};
constexpr uint32_t VTX_BLOCK = 4u << 20, VTX_BLOCKS = 4096;
extern VtxBlock g_vtx[VTX_BLOCKS];
VtxBlock* vtx_take(uint32_t least);  // held once by the caller; waits until the renderer is there
void vtx_drop(VtxBlock* b);
constexpr size_t VTX_HEAD = 15;      // a DRAW's bytes before the counts

struct Record : std::vector<uint8_t, RawAlloc<uint8_t>> {
    using Base = std::vector<uint8_t, RawAlloc<uint8_t>>;
    std::vector<VtxBlock*> blocks;   // held
    size_t vbytes = 0;               // of vertices
    Record() = default;
    explicit Record(size_t n) : Base(n) {}
    Record(Record&& o) noexcept : Base(std::move(o)), blocks(std::move(o.blocks)), vbytes(o.vbytes) { o.blocks.clear(); o.vbytes = 0; }
    Record& operator=(Record&& o) noexcept {
        if (this == &o) return *this;
        let_go();
        Base::operator=(std::move(o));
        blocks = std::move(o.blocks);
        vbytes = o.vbytes;
        o.blocks.clear();
        o.vbytes = 0;
        return *this;
    }
    ~Record() { let_go(); }
    void let_go() { for (VtxBlock* b : blocks) vtx_drop(b); blocks.clear(); vbytes = 0; }
    void clear() { Base::clear(); let_go(); }
    void use(VtxBlock* b) {
        for (size_t i = blocks.size(), k = 0; i && k < 4; ++k) if (blocks[--i] == b) return;       // (now and then held twice: no harm)
        ++b->refs;
        blocks.push_back(b);
    }
};
constexpr int TEX_PACKED = 0x80;     // in a TEXUP's levels: BC1
constexpr size_t TEX_HEAD = 11;      // a TEXUP's bytes before block and offset
size_t tex_pixels(int w, int h, int levels);      // bytes of all levels
// A record with the vertices in it: each piece its count, then its vertices; and with the textures' pixels
// (captures are kept so, and gx.cpp compares its two ways by it); and back.
std::vector<uint8_t> record_inline(const uint8_t* p, const uint8_t* end);
Record record_placed(const uint8_t* p, const uint8_t* end);

enum : uint8_t { VC_BP = 1, VC_XF, VC_DRAW, VC_TEXUP, VC_TEXBIND, VC_TEXEFB, VC_FRAME, VC_DRAWDONE, VC_TEXDROP };
enum : uint8_t { VTX_COL0 = 1, VTX_COL1 = 2, VTX_NRM = 4, VTX_NBT = 8, VTX_MTX = 16, VTX_SMALL = 32 };   // VTX_MTX: matrices chosen per vertex; VTX_SMALL: SVtx, not GVtx (nothing to the shaders)

// gxshader.cpp: a register that shapes a program's code, masked to the bits
// the generator reads; space 'b' BP, 'x' XF, 'v' the draw's VTX_* flags
struct GxShaderReg { char space; uint16_t addr; uint32_t value; };
constexpr int GX_SHADER_REGS_MAX = 128;
int gx_shader_regs(const uint32_t* bp, const uint32_t* xf, uint8_t vflags, GxShaderReg* out);
constexpr int GX_SHADER_PACKED = 52;
// The far end of a draw's depth range. Drawn where it is "not behind" what is there, without writing the depth: often on the very plane of
// what is behind it (the dots of the Colour menu on their panel), and the console finds the same depth for both. Here the last bit may
// differ: whole blocks of them were missing on the Adreno 740, triangles on an NVIDIA (1 Jan 2027). So such a draw comes nearer by a few
// of the console's 2^24 steps; two were enough on both. WIIKIT_ZNEAR=N: another number, 0 none (tests).
float gx_depth_far(uint32_t zmode);
void gx_shader_pack(const uint32_t* bp, uint8_t vflags, uint32_t* g);      // the registers as the general effect reads them
void gx_shader_general(std::string& vs, std::string& fs);

// video.cpp
bool video_enabled();                       // false with --no-video: the stream is parsed only
// Takes the record and leaves it empty; waits while the renderer has
// frames_ahead frames queued, at most wait_ms (-1: as long as it takes).
// False if the time ran out: the record is left as it was.
bool video_submit(Record& rec, int frames, int wait_ms = -1, const std::chrono::steady_clock::time_point* at = nullptr);   // at: when the game was done with it, if not now
void video_gp_thread_begins();        // gx.cpp's own thread for the commands, from itself: named, watched, hinted
void video_set_xfb(uint32_t top_field_addr); // VI: the XFB being scanned out (physical)
void video_sixty(bool on);                   // the game itself draws at every retrace: no in-between pictures, and none of its own lost
void video_retrace();                        // VI: a vertical retrace happened
void video_set_lines(uint32_t lines);        // VI: lines of picture scanned out (of 480 for NTSC)
// The EFB as the CPU reads it (GXPeekARGB, GXPeekZ at 0xC8000000): once
// everything submitted so far is drawn, the EFB read back at its native
// 640 x 528, ARGB and 24-bit Z per pixel, rows top first. Waits for the
// renderer; false with --no-video.
bool video_efb_read(std::vector<uint32_t>& argb, std::vector<uint32_t>& z);
// the EFB copy to texture at addr, at its native size w x h, as RGBA rows
// from the top (as a texture unit reads it); in the queue's order
bool video_copy_read(uint32_t addr, int w, int h, std::vector<uint8_t>& rgba);
// several, with one wait for the GPU: asked for in the queue's order, there when `ready` (video_copies_wait)
struct VideoCopy { uint32_t addr; int w, h; std::vector<uint8_t> rgba; };
struct VideoCopies { std::vector<VideoCopy> all; std::mutex mx; std::condition_variable cv; bool ready = false; };
bool video_copies_ask(const std::shared_ptr<VideoCopies>& c);
void video_copies_wait(VideoCopies& c, bool game);       // game: on a thread of the game's, which takes interrupts meanwhile

// WIIKIT_WIDE=20:9 (or 2.2222), a trial: the picture is that wide; 0 = as the console has it. The port tells the game's camera.
float video_wide();
// With it: the scales (x, y) of the flat view a light has of the figures, for their shadows; what is drawn with them is no sign and keeps its shape.
void video_light_view(float x, float y);
void video_set_wide(float w);                // tests: another shape from the next frame on (the screen's own stays)
// Tests: this written into the game's commands (as VIDEO_BELOW_MARK is): the next picture for the screen goes to DIR/NUMBER.png, and what was moved to an
// edge in it to DIR/NUMBER.txt (left, top, right, bottom as 16:9 has it, then left and right where it went; 0..1).
constexpr uint32_t VIDEO_SHOT_MARK = 0x7D;
void video_shots(const std::string& dir);

struct VideoOptions {
    bool enabled = true;
    double scale = 0;                        // (in quarters: 2.25 is 1080 lines) internal resolution: EFB x scale; 0 = from the window's height
    double scene_scale = 0;                  // in cutscenes (video_set_scene); 0 = the same
    int frames_ahead = 2;                    // frames the game may record before the renderer draws them
    const char* dump_dir = nullptr;          // PNGs of presented frames
    int dump_every = 60;                     // one PNG every N retraces
    double quit_after = 0;                   // seconds; 0 = run until the window closes
    bool widescreen = false;                 // the console's screen is 16:9 (SYSCONF), else 4:3
    bool fullscreen = false;                 // start fullscreen (borderless, at the desktop's mode)
    int window_w = 0, window_h = 0;          // the window's size; 0 = 720 lines at the screen's shape
    std::string keys;                        // the key file: the Remote's buttons on keys and mouse buttons
    std::string shader_cache;                // a directory for linked programs' binaries; empty = none
    // The shader list: each program the game has used, as the registers that
    // shape it (one line each). Those not in the shader cache are linked in
    // the background as the game starts, before it first draws with them.
    std::string shader_list;                 // the list this machine's runs add to; empty = none
    std::vector<std::string> shader_lists;   // lists only read (--shader-list): a port's own
    bool inbetween = false;                  // draw a picture halfway between two frames of a 30 fps game (inbetween.h); F10
    bool inbetween_scenes = false;           // in a cutscene too (video_set_scene); else those stay as the game draws them
    int input = -1;                          // channel 1's sources, INPUT_MODE_* (windows.h has INPUT_*); -1: the key file's
};
enum { INPUT_MODE_AUTO, INPUT_MODE_PAD, INPUT_MODE_KEYBOARD };
void video_configure(const VideoOptions& o);
// The game says it is in a cutscene, or no longer: for the frames handed over from now on.
void video_set_scene(bool on);
// An option changed while the game runs, from any thread (a port's menu): name and value as in the port's settings.
void video_option(const std::string& name, const std::string& value);
// An option the runtime does not know goes to the game's own layer: true if it is one of its own.
extern bool (*video_game_option)(const std::string& name, const std::string& value);
// A port's own pause menu, called on the renderer's thread with the game standing still; true: quit.
void video_set_menu(bool (*menu)());
// A second screen below the first (option "bottom-screen", off by default; Vulkan). Parts of the game's display leave the top picture for
// it: what is drawn while the BP register VIDEO_BELOW_MARK, which the console does not have, holds 1 or 2 (left, right); + 4: large, it
// wants the room of the other, too; + 8: a thing that puts the picture aside, draws in its place, copies that and puts the picture back:
// all of this stays on top, and only what is drawn after the second copy goes below. The port's layer
// writes it into the game's commands, as long as video_below() says so; with no screen there, everything is on top as ever.
// + 16: a hint about a button (seek, and what A does now), for video_prompts.
constexpr uint32_t VIDEO_BELOW_MARK = 0x7E;
// With WIIKIT_WIDE, in the same mark: this stands at the left or the right edge of the wider picture, not where 16:9 had it. APART: a thing as
// with + 8: what it draws in the picture's place stays as 16:9 has it, and only what comes after the second copy goes to the edge.
enum { VIDEO_EDGE_LEFT = 32, VIDEO_EDGE_RIGHT = 64, VIDEO_EDGE_APART = 128 };
// With a controller on the touch screen (video_touch): bit 8 while the game shows its hint for seeking, which is then left out of the
// picture; the lower bits: the field of the game's action pictures it shows (columns 0 to 3, then rows) + 1, or 0.
uint32_t video_prompts();
bool video_touched();                                  // it is on the screen, so the layer writes that mark
bool video_below();
#ifdef __ANDROID__
struct ANativeWindow;
void video_below_window(ANativeWindow* w, int width, int height);      // the lower screen's window, its reference goes with it; null: gone. From any thread.
#endif
// A question from a thread of the game's, which waits: a box with two buttons. true: the first one. The second one ends the program.
bool video_ask(const std::string& title, const std::string& text, const std::string& yes, const std::string& quit);
// The buttons of the pad that are the port's own, not the game's (option "buttons"), told by name at each press; on the renderer's thread.
void video_set_actions(void (*pressed)(const std::string& name));
// A report: the last ten seconds' pictures (WIIKIT_KEEP=1 keeps them) into a folder that exists, while the
// game goes on. The sink writes one picture (RGBA, top row first; false: it could not), on a thread of its
// own; without one they become PNGs. done: all are written. False: none are kept, or another is on its way.
using VideoPictureSink = bool (*)(const std::string& path, int w, int h, const uint8_t* rgba);
void video_set_report(VideoPictureSink sink, void (*done)(const std::string& dir, int pictures));
void video_picture(const std::string& dir);          // one small picture of the screen, as "picture" in this folder, to the same sink
bool video_report(const std::string& dir);
bool video_write_picture(const std::string& path, int w, int h, const uint8_t* rgba);   // one, to the sink; without one a PNG
// Where the game is, in the game's own numbers, as its layer says.
void video_set_place(const std::string& place);
std::string video_place();
const char* video_renderer();                        // "Vulkan" or "OpenGL": what draws in this run
// The last second: game frames a second | pictures a second | delay in ms | resolution | 1 in a cutscene
std::string video_stats();
// Vulkan was asked for, but OpenGL draws: it could not be had, or the last start with it did not get as far as the
// game. Told once, on the renderer's thread, before the first picture.
void video_set_fell(void (*told)(const std::string& why));
// The driver the player chose (WIIKIT_DRIVER) did not open, and the device's own is in use.
void video_set_driver_off(void (*told)(const std::string& why));
// The host's input as a Wii Remote (read by wpad.cpp): WPAD core button
// bits; the pointer over the picture VI shows, -1..1 with y down, when the
// mouse is inside it; shake while the Remote is to be shaken.
// tilt: 0 level, pointing at the screen; +1 or -1 raised, pointing up (the
// sign of KPAD's acc.z then, while a game's expectation is found out)
// The Nunchuk (for a game that plays with one: wpad_set_nunchuk): C and Z in
// buttons (KPAD's 0x4000, 0x2000), its stick sx, sy (-1..1, y up).
struct PadState { uint32_t buttons = 0; float x = 0, y = 0; bool pointer = false, shake = false; int tilt = 0; float sx = 0, sy = 0; };
PadState video_pad();
// A Classic Controller on each of the four channels (for a game that plays
// with one: wpad_set_classic). Gamepads (SDL's: XInput, DualShock and
// DualSense, Switch Pro...) are Classic Controllers, on channels in the
// order they are plugged in; channel 1 (chan 0) is also the keyboard and
// the mouse buttons (the key file's [Classic Controller]), merged with its
// pad: buttons OR'd, each stick from whichever source is deflected more.
// Buttons are KPAD's Classic bits; sticks -1..1, y up; triggers 0..1.
struct ClassicState { bool connected = false; uint32_t buttons = 0; float lx = 0, ly = 0, rx = 0, ry = 0, lt = 0, rt = 0; };
ClassicState video_classic(int chan);
ClassicState video_classic_look(int chan);     // the same for the game itself: each look shows one change of a touched button, so none is lost
// A controller drawn on a touch screen, for channel 1: what is held on it, bit by bit in the order a b x y l r zl zr plus minus home up
// down left right, and its sticks as above; joined with the pad's. off: it is not on the screen. Any thread.
void video_touch(bool on, uint32_t buttons, float lx, float ly, float rx, float ry);
// The Remote's motor on a channel: its pad rumbles (the Remote's own on
// channel 1 when a pad is there).
void video_set_rumble(int chan, bool on);
// Relative mouse, for a port that turns the mouse's motion into a stick or a
// view: the cursor is captured while the window has the focus (released for
// the pause box), and the motion is summed until taken.
void video_set_relative_mouse(bool on);
void video_take_mouse_motion(float& dx, float& dy);

// WIIKIT_PERF=1: where a frame's time goes, reported every second by the
// renderer. Nanoseconds, summed since the last report.
struct VideoPerf {
    std::atomic<uint64_t> vtx{0};       // guest side: decoding vertices
    std::atomic<uint64_t> tex{0};       // guest side: decoding textures
    std::atomic<uint64_t> wait{0};      // guest side: waiting for the renderer to take a record
    std::atomic<uint64_t> draw{0};      // the renderer: executing records
    std::atomic<uint64_t> present{0};   // the renderer: presenting (the swap waits for the GPU)
};
// ns, for many short stretches a frame: on arm64 the processor's counter read
// directly (the system's clock cost the game's thread 3% on a phone).
inline uint64_t vperf_now() {
#ifdef __aarch64__
    static const double ns = [] { uint64_t hz; __asm__("mrs %0, cntfrq_el0" : "=r"(hz)); return 1e9 / (double)hz; }();
    uint64_t t;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(t));
    return (uint64_t)((double)t * ns);
#else
    return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
#endif
}
extern VideoPerf g_vperf;
extern bool g_vperf_on;
extern std::atomic<int> g_tex_packed;       // 1: the console's compressed textures go to the chip as they are (it can, and it is wanted)
extern std::atomic<int> g_game_tid;       // Android: the game's main thread (os.cpp), 0 until it runs

void write_png(const std::string& path, int w, int h, const uint8_t* rgba);   // RGBA8, top row first
// Runs the window and the renderer on the calling thread (the process's main
// thread) until the window is closed; the game runs on its own threads.
void video_run(const char* title);
