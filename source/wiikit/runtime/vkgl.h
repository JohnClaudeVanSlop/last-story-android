// wiikit runtime — the renderer on Vulkan 1.3 (vkgl.cpp).
//
// video.cpp keeps the GX state, the textures' names, the in-between pictures and
// all that is read back, whatever draws. What it does seldom (textures, copies
// between them, clears, read-backs) it asks for through gl.h's functions, which
// vkgl_load fills in; what it does thousands of times a frame goes through the
// functions here.
#pragma once
#include "gl.h"
#include "video.h"

extern bool g_vk;                                    // the renderer runs on Vulkan

struct SDL_Window;
// Finds a driver and a graphics chip that will do. False, and why, if there is
// none: then OpenGL draws. Before the window, which is made for one or the other.
bool vkgl_open(bool debug, std::string& why);
// Android, WIIKIT_DRIVER: a driver file of the player's own (Adreno chips; port: libdriver.so). If it does not open, the
// device's own driver is taken, and this says why ("" : none chosen, or it is in use).
const std::string& vkgl_driver_fault();
bool vkgl_bc1();                                        // the chip reads BC1 textures
constexpr unsigned VKGL_RGBA8 = 0x8058, VKGL_BC1A = 0x83F1, VKGL_BC2 = 0x83F2, VKGL_BC3 = 0x83F3, VKGL_BC7 = 0x8E8C;      // a texture pack's (hdtex.h), if vkgl_bc1()
constexpr unsigned VKGL_BC1 = 0x83F0;                   // glTextureStorage2D's name for them (GL_COMPRESSED_RGB_S3TC_DXT1_EXT)
bool vkgl_window(SDL_Window* win, std::string& why); // the window's surface
void vkgl_load();                                    // gl.h's functions
const char* vkgl_name();                             // the chip and its driver
uint64_t vkgl_faults();                              // what the validation layer said (debug)

// ---- shaders: a program is known by a number, its pipelines are made as draws ask for them -------
// folder: where the driver's own cache, translated shaders and the list of pipelines are kept.
// packs: files with shaders translated beforehand; lists: pipelines a port knows of.
struct VkglWarm { std::string folder; std::vector<std::string> packs, lists; };
void vkgl_warm(const VkglWarm& w, bool (*source)(const std::string& line, std::string& vs, std::string& fs));
void vkgl_hold(bool on);                             // the background work waits
GLuint vkgl_program(const std::string& vs, const std::string& fs, const std::string& line, const uint32_t* packed);    // line: its registers, for the list; packed: for the general effect (gx_shader_pack)
void vkgl_general(const std::string& vs, const std::string& fs);           // before vkgl_warm: the effect that stands in for one still being made
void vkgl_save();                                    // the driver's cache to its file, if there is anything new
int vkgl_made(bool reset);                           // pipelines a draw had to wait for
// Translates every program of the lists into one file (a build's work, not a game's).
bool vkgl_pack(const std::vector<std::string>& lists, const std::string& to, bool (*source)(const std::string&, std::string&, std::string&));

// ---- draws ----------------------------------------------------------------------------------------
// deep: a draw's outcome hangs on the depth (test: one has its test on, and be it "always"). over: this area's every pixel
// is painted over by the first draw, whatever was there.
struct VkglPass { int x0 = 0, y0 = 0, x1 = 0, y1 = 0; bool known = false, test = false, write = false, deep = false; int over[4] = {}; };
bool vkgl_present_below(void* w, int ww, int wh, GLuint tex);      // this picture on a second window (SDL's; on Android an ANativeWindow), as large as it; null: the window is going away
bool vkgl_passing(GLuint fbo);                       // a pass over this framebuffer is open
// What is drawn until the pass ends: the area, and whether the depth is tested
// and written. Not known: all of it. A phone's chip loads and stores that much.
void vkgl_expect(const VkglPass& p);
// XF memory packed as GLES_XF has it lies in two blocks: most draws change only the matrices.
constexpr uint32_t VKGL_MATRIX_WORDS = 0x160;        // the first of it: positions' and normals' matrices
constexpr size_t VKGL_PS_BYTES = 512;
bool vkgl_uniform_room();                            // true: all blocks have to be sent anew
uint8_t* vkgl_uniform(int which, size_t bytes);      // 0: XF memory after the matrices, 1: the pixels' block, 2: the matrices; to be filled at once
void vkgl_textures(const GLuint name[8], const uint32_t mode[8][2]);       // of each map (0: none), and its BP mode registers
bool vkgl_textures_stale();                          // they have to be named again

struct VkglDraw {
    GLuint fbo, prog;
    uint8_t prim;
    bool small, has_alpha;
    uint32_t cull, zmode, cmode, dstalpha;           // BP 0x00's cull field, 0x40, 0x41, 0x42
    float view[4];                                   // x, y, width, height
    int cut[4];
    const uint8_t* counts;                           // u32 of each piece
    uint32_t pieces, vertices;
    const VtxBlock* block;                           // where they are; or not in a block: at `own`
    uint32_t offset;
    const void* own;
};
void vkgl_draw(const VkglDraw& d);
// from the framebuffer's colour or depth into a texture, as COPY_FS in video.cpp does it
void vkgl_copy(GLuint fbo, GLuint to, int w, int h, int x, int y, bool half, int fmt, bool depth, int intensity, bool has_alpha, float step = 0);      // step: source pixels for each of the copy's, averaged; 0: one, or two for half
void vkgl_kind(int kind);                            // what is drawn from here on, if it goes in parts
void vkgl_split(int draws);                          // a frame goes to the chip in parts, after a copy with so many draws or more before it; 0: whole
void vkgl_apart(bool on);                                // finished pictures go to the screen from a thread of their own
void vkgl_copies(int way);
void vkgl_joining(bool on);                          // neighbouring draws with the same state go out as one
void vkgl_idle_tests(bool on);                               // copies out of the picture: 0 one program for all, 1 one for each kind
double vkgl_waited();                                // ms this thread waited for the chip or the screen, since the last call
void vkgl_chip(double ms[3]);                        // what the chip took since the last call, by kind, as far as is known
void vkgl_report(double s, int tried);               // WIIKIT_PERF
void vkgl_submit(int kind);                          // off to the chip; kind, for the times: 0 a frame, 1 an in-between picture

// ---- the screen -------------------------------------------------------------------------------------
void vkgl_present_begin();                           // from here on gl.h's functions work beside a frame being drawn
void vkgl_show(GLuint tex, int x, int y, int w, int h, int window_w, int window_h);          // the texture there, black around it; framebuffer 0 reads as that
bool vkgl_present();                                 // false: the screen took no picture
void vkgl_sleep();                                   // the window goes away; nothing is drawn until vkgl_wake
void vkgl_wake();
bool vkgl_awake();                                   // there is a window to show pictures in (made anew if need be)

// ---- memory and times -------------------------------------------------------------------------------
void vkgl_block(VtxBlock& b);                        // makes its memory; from any thread
void vkgl_level(GLuint tex, int level, int w, int h, uint64_t buffer, size_t at);      // glTextureSubImage2D of a whole level, its pixels in a block
uint64_t vkgl_now();                                 // the submission being recorded: what is let go now is free ...
uint64_t vkgl_done();                                // ... when this has reached it
void vkgl_times(double ms[3]);                       // adds what the chip took, by kind (2: the screen)
