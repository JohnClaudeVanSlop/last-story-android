// wiikit — the GX record drawn with Vulkan 1.3 (vkgx.cpp). A trial, apart from
// the renderer the games run with (runtime/video.cpp, OpenGL): it draws the
// frames that one captures (WIIKIT_CAPTURE), for pictures and times to compare.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

// as video.cpp keeps it, and as a capture's 'S' part holds it
struct VkGxState { uint32_t bp[0x100], xf[0x1058]; int32_t reg[4][4], konst[4][4]; uint64_t src[8]; };

struct VkGxOptions {
    std::string device;        // a part of the wanted device's name; empty: a real graphics chip before a drawn one
    std::string driver;        // a driver file to load Vulkan from; empty: the system's
    std::string spirv;         // a folder that keeps the translated shaders; without a translator in the program, the only source of them
    std::string pipelines;     // a file that keeps the driver's own pipeline cache
    bool debug = false;        // the validation layer, with its synchronisation checks
    bool no_dual = false;      // as on a chip without a second blend colour
};

struct VkGxStats {
    uint64_t frames, draws, calls, passes, copies, uploads, upload_bytes, programs, pipelines, sets, uniforms, two_alphas, no_logic, blind, with_depth, pixels, vertices, vertex_bytes;
    double gpu_ms, wait_ms, build_ms;      // the chip's own time; waiting for it; making shaders and pipelines
    int gpu_frames;
};

struct VkGxPicture { int w = 0, h = 0; std::vector<uint8_t> px; };       // RGBA, top row first

constexpr uint8_t VTX_PLACED = 64;                   // a trial: the draw's vertices lie in vkgx_place's memory, not in the record
uint8_t* vkgx_place(size_t bytes);

void vkgx_open(const VkGxOptions& o);
void vkgx_scale(int quarters);                       // before the first frame
void vkgx_load(const VkGxState& s);
void vkgx_texture(uint32_t id, int w, int h, int levels, const uint8_t* px);          // every level, one after another
void vkgx_copy(uint32_t addr, int w, int h, const uint8_t* px);                       // an EFB copy the capture starts with
// Runs a piece of the record. frame() is called at each frame's end, when the
// picture is known; true: read it back into `picture` (waits for the chip).
void vkgx_run(const uint8_t* p, size_t n, bool (*want)(), void (*picture)(const VkGxPicture&));
void vkgx_finish();                                  // waits until the chip is done
VkGxStats vkgx_stats(bool reset);
uint64_t vkgx_errors();                              // what the validation layer said
void vkgx_close();                                   // writes the pipeline cache
