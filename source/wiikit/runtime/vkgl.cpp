// wiikit runtime — the renderer on Vulkan 1.3 (vkgl.h).
//
// Two streams of commands: the frame's, and the screen's, which goes on while a
// frame is being recorded. A frame is two command buffers sent together: first
// all texture uploads, then the draws, so that no upload splits a render pass; a
// texture that a draw of this submission has read already gets a new image.
// Vertices lie where the game's side wrote them (VtxBlock) and are not copied.
// Clears of the EFB wait for the next pass and become its load operation.
#define VK_NO_PROTOTYPES
#include "vkgl.h"
#include "rt.h"
#include <map>
#include <SDL3/SDL.h>
#ifdef __ANDROID__
#define VK_USE_PLATFORM_ANDROID_KHR
#include <dlfcn.h>
#endif
#include <vulkan/vulkan.h>
#include <SDL3/SDL_vulkan.h>
#include <shaderc/shaderc.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <cstring>
#include <cctype>
#include <filesystem>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>
#include <unordered_map>
#include <unordered_set>

bool g_vk = false;

namespace {

using Clock = std::chrono::steady_clock;
double ms_since(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

#define say(...) rt_log("vulkan: " __VA_ARGS__)
struct Fail { std::string why; };
bool opening = false;                                // then a failure is told, and OpenGL draws
[[noreturn]] void die(const char* what, long r = 0) {
    if (opening) throw Fail{std::string(what) + (r ? " (" + std::to_string(r) + ")" : "")};
    rt_die("vulkan: %s (%ld)", what, r);
}
#define VK(call) do { VkResult r_ = (call); if (r_ != VK_SUCCESS) die(#call, r_); } while (0)

// ---- the driver's functions ---------------------------------------------------------------------
#define I_FUNCS(X)                                                                                  \
    X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties2) X(vkGetPhysicalDeviceFeatures2) \
    X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceQueueFamilyProperties)              \
    X(vkGetPhysicalDeviceFormatProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr)                 \
    X(vkEnumerateDeviceExtensionProperties)                                                         \
    X(vkDestroySurfaceKHR) X(vkGetPhysicalDeviceSurfaceSupportKHR)                                  \
    X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) X(vkGetPhysicalDeviceSurfaceFormatsKHR)            \
    X(vkGetPhysicalDeviceSurfacePresentModesKHR)
#define D_FUNCS(X)                                                                                  \
    X(vkGetDeviceQueue) X(vkCreateCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer)  \
    X(vkEndCommandBuffer) X(vkResetCommandPool) X(vkQueueSubmit2) X(vkCreateSemaphore)              \
    X(vkDestroySemaphore) X(vkWaitSemaphores) X(vkGetSemaphoreCounterValue)                         \
    X(vkDeviceWaitIdle) X(vkAllocateMemory) X(vkFreeMemory)                                         \
    X(vkMapMemory) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements)            \
    X(vkBindBufferMemory) X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements)        \
    X(vkBindImageMemory) X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateSampler)              \
    X(vkCreateShaderModule) X(vkCreateDescriptorSetLayout) X(vkCreatePipelineLayout)                \
    X(vkCreateDescriptorPool) X(vkResetDescriptorPool) X(vkAllocateDescriptorSets)                  \
    X(vkUpdateDescriptorSets) X(vkCreateGraphicsPipelines) X(vkCreatePipelineCache)                 \
    X(vkGetPipelineCacheData) X(vkCreateQueryPool) X(vkGetQueryPoolResults) X(vkCmdResetQueryPool) X(vkCmdBeginQuery) X(vkCmdEndQuery) \
    X(vkCmdWriteTimestamp2) X(vkCmdPipelineBarrier2) X(vkCmdBeginRendering) X(vkCmdEndRendering)    \
    X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdBindVertexBuffers)                       \
    X(vkCmdBindIndexBuffer) X(vkCmdDraw) X(vkCmdDrawIndexed) X(vkCmdSetViewport)                    \
    X(vkCmdSetScissor) X(vkCmdSetCullMode) X(vkCmdSetDepthTestEnable) X(vkCmdSetDepthWriteEnable)   \
    X(vkCmdSetDepthCompareOp) X(vkCmdSetPrimitiveTopology) X(vkCmdSetPrimitiveRestartEnable)        \
    X(vkCmdClearAttachments) X(vkCmdBlitImage) X(vkCmdCopyImage) X(vkCmdCopyBufferToImage)          \
    X(vkCmdCopyImageToBuffer) X(vkCmdPushConstants)                                                 \
    X(vkCreateSwapchainKHR) X(vkDestroySwapchainKHR) X(vkGetSwapchainImagesKHR)                     \
    X(vkAcquireNextImageKHR) X(vkQueuePresentKHR)
#define DEFINE(n) PFN_##n n = nullptr;
I_FUNCS(DEFINE)
D_FUNCS(DEFINE)
#undef DEFINE

std::atomic<uint64_t> faults{0};                         // (the driver may tell of them from two threads)
VkInstance inst;
VkPhysicalDevice phys;
VkDevice dev;
VkQueue queue, queue_hand = VK_NULL_HANDLE;              // the second hands the pictures over (Hand), if the chip has one
uint32_t family = 0;
VkPhysicalDeviceMemoryProperties mem_props;
VkPhysicalDeviceLimits limits;
bool load_none = false;                                  // a pass can have the depth with it and not load it
bool has_dual = false, has_logic = false, unified = false, depth_blits = false;
double tick_ns = 1;
VkPipelineCache pipe_cache;
std::string chip_name;

VKAPI_ATTR VkBool32 VKAPI_CALL on_message(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT,
                                          const VkDebugUtilsMessengerCallbackDataEXT* d, void*) {
    if (++faults <= 20) say("%s: %s", sev & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT ? "error" : "warning", d->pMessage);
    return VK_FALSE;
}

// ---- the pen ---------------------------------------------------------------------------------------
// The driver's own work for a draw (vkCmd...) takes about as long as all the rest of the renderer's. It waits in a ring,
// in order, for a thread that does nothing else: that one alone writes the frame's command buffer, and it hands in the
// submissions of both streams. Everything else, the images' states and the uniforms among it, stays with the renderer.
// WIIKIT_VKPEN=0: the renderer's thread does it all, as up to 0.7.
constexpr size_t PEN_RING = 8u << 20;                    // a frame with its picture between takes about 0.5 MB
struct PenOp { void (*run)(void*); size_t size; };       // none: the ring goes on at its start
bool pen_on = false;                                     // vkgl_load
alignas(64) uint8_t pen_ring[PEN_RING];
alignas(64) std::atomic<uint64_t> pen_in{0};             // bytes ever put in; apart in memory, each has one writer
alignas(64) std::atomic<uint64_t> pen_out{0};            // and worked off
alignas(64) std::atomic<bool> pen_asleep{false};
std::mutex pen_mx;
std::condition_variable pen_cv;
std::atomic<uint64_t> pen_ns{0}, submit_ns{0}, submit_most{0};      // at work; of it in vkQueueSubmit2; the longest of those
double pen_waited = 0;                                   // the renderer for it, ms
std::atomic<uint64_t> handed_in[2] = {};                 // each stream's last submission that vkQueueSubmit2 is done with
[[gnu::noinline]] void pen_wake() {
    std::lock_guard<std::mutex> lk(pen_mx);
    pen_cv.notify_one();
}
[[gnu::noinline]] void pen_until(uint64_t to) {          // it is that far
    const auto t0 = Clock::now();
    while (pen_out.load(std::memory_order_acquire) < to) std::this_thread::sleep_for(std::chrono::microseconds(50));
    pen_waited += ms_since(t0);
}
inline void pen_wait() {                                 // with everything
    if (const uint64_t to = pen_in.load(std::memory_order_relaxed); pen_out.load(std::memory_order_acquire) < to) pen_until(to);
}
bool held_draws = false;                                 // draws wait to be joined with the next (vkgl_draw)
void draws_out();
template <class F> void pen(F f) {
    if (held_draws) draws_out();                         // what comes now comes after them
    if (!pen_on) { f(); return; }
    static_assert(alignof(F) <= 16);
    constexpr size_t n = sizeof(PenOp) + (sizeof(F) + 15) / 16 * 16;
    static_assert(sizeof(PenOp) == 16 && n < 4096);
    uint64_t at = pen_in.load(std::memory_order_relaxed);
    const size_t left = PEN_RING - at % PEN_RING;
    const uint64_t end = at + (left < n ? left : 0) + n;
    if (end > PEN_RING && pen_out.load(std::memory_order_acquire) < end - PEN_RING) pen_until(end - PEN_RING);
    if (left < n) { new (pen_ring + at % PEN_RING) PenOp{nullptr, left}; at += left; }
    auto* o = new (pen_ring + at % PEN_RING) PenOp{[](void* q) { F& g = *static_cast<F*>(q); g(); g.~F(); }, n};
    new (o + 1) F(std::move(f));
    pen_in.store(end);
    if (pen_asleep.load()) pen_wake();
}
void pen_thread() {
#ifdef __ANDROID__
    pthread_setname_np(pthread_self(), "pen");
#endif
    uint64_t at = 0;
    for (int naps = 0;;) {
        const uint64_t to = pen_in.load();
        if (to == at) {                                  // a short nap costs less than being woken
            if (naps < 20) { ++naps; std::this_thread::sleep_for(std::chrono::microseconds(50)); continue; }
            std::unique_lock<std::mutex> lk(pen_mx);
            pen_asleep.store(true);
            pen_cv.wait(lk, [&] { return pen_in.load() != at; });
            pen_asleep.store(false);
            naps = 0;
            continue;
        }
        naps = 0;
        const auto t0 = Clock::now();
        while (at != to) {
            auto* o = reinterpret_cast<PenOp*>(pen_ring + at % PEN_RING);
            const size_t n = o->size;
            if (o->run) o->run(o + 1);
            at += n;
            pen_out.store(at, std::memory_order_release);
        }
        pen_ns += (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t0).count();
    }
}

uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags need, VkMemoryPropertyFlags like = 0) {
    for (VkMemoryPropertyFlags want : {need | like, need})
        for (uint32_t i = 0; i < mem_props.memoryTypeCount; ++i)
            if (bits >> i & 1 && (mem_props.memoryTypes[i].propertyFlags & want) == want) return i;
    die("no memory of the kind needed");
}

// ---- images: memory in blocks, cut first fit (the renderer's thread alone) ------------------------------
struct Hole { VkDeviceSize at, n; };
struct Block { VkDeviceMemory m; uint32_t type; std::vector<Hole> free; };
struct Mem { int block = -1; VkDeviceSize at = 0, n = 0; };
std::vector<Block> blocks;
// Fresh memory takes the Adreno 15 to 25 ms a block, in the middle of a new place's first frame: two are kept ready
struct Ahead { std::mutex mx; std::condition_variable cv; std::vector<VkDeviceMemory> ready; uint32_t type = ~0u; } ahead;
constexpr VkDeviceSize BLOCK_BYTES = 64u << 20;
void ahead_thread() {
    std::unique_lock<std::mutex> lk(ahead.mx);
    for (;;) {
        ahead.cv.wait(lk, [] { return ahead.ready.size() < 2; });
        const VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, BLOCK_BYTES, ahead.type};
        lk.unlock();
        VkDeviceMemory m;
        if (vkAllocateMemory(dev, &a, nullptr, &m) != VK_SUCCESS) return;      // little is left: made when needed, as before
        lk.lock();
        ahead.ready.push_back(m);
    }
}
VkDeviceMemory block_get(uint32_t type, VkDeviceSize size) {
    if (size == BLOCK_BYTES) {
        std::lock_guard<std::mutex> lk(ahead.mx);
        if (ahead.type == ~0u) { ahead.type = type; std::thread(ahead_thread).detach(); }      // (the first kind asked for is the pictures')
        else if (ahead.type == type && !ahead.ready.empty()) {
            const VkDeviceMemory m = ahead.ready.back();
            ahead.ready.pop_back();
            ahead.cv.notify_one();
            return m;
        }
    }
    const VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, size, type};
    VkDeviceMemory m;
    VK(vkAllocateMemory(dev, &a, nullptr, &m));
    return m;
}
Mem mem_get(const VkMemoryRequirements& r) {
    const uint32_t type = mem_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    for (int pass = 0;; ++pass) {
        for (size_t b = 0; b < blocks.size(); ++b) {
            if (blocks[b].type != type) continue;
            auto& f = blocks[b].free;
            for (size_t i = 0; i < f.size(); ++i) {
                VkDeviceSize at = (f[i].at + r.alignment - 1) / r.alignment * r.alignment, end = f[i].at + f[i].n;
                if (at + r.size > end) continue;
                Hole before{f[i].at, at - f[i].at}, after{at + r.size, end - at - r.size};
                f.erase(f.begin() + (ptrdiff_t)i);
                if (after.n) f.insert(f.begin() + (ptrdiff_t)i, after);
                if (before.n) f.insert(f.begin() + (ptrdiff_t)i, before);
                return {(int)b, at, r.size};
            }
        }
        if (pass) die("no place in a fresh block of memory");
        const VkDeviceSize size = std::max<VkDeviceSize>(r.size, BLOCK_BYTES);
        Block b{};
        b.m = block_get(type, size);
        b.type = type;
        b.free.push_back({0, size});
        blocks.push_back(std::move(b));
    }
}
void mem_free(const Mem& m) {
    auto& f = blocks[(size_t)m.block].free;
    size_t i = 0;
    while (i < f.size() && f[i].at < m.at) ++i;
    f.insert(f.begin() + (ptrdiff_t)i, {m.at, m.n});
    if (i + 1 < f.size() && f[i].at + f[i].n == f[i + 1].at) { f[i].n += f[i + 1].n; f.erase(f.begin() + (ptrdiff_t)i + 1); }
    if (i && f[i - 1].at + f[i - 1].n == f[i].at) { f[i - 1].n += f[i].n; f.erase(f.begin() + (ptrdiff_t)i); }
}

struct Img {
    VkImage i = VK_NULL_HANDLE;
    VkImageView v = VK_NULL_HANDLE;
    Mem m;
    int w = 0, h = 0, levels = 0;
    bool depth = false;
    VkImageLayout lay = VK_IMAGE_LAYOUT_UNDEFINED;       // as the commands recorded so far leave it
    VkPipelineStageFlags2 st = 0;
    VkAccessFlags2 ac = 0;
    uint64_t touched[2] = {};                            // the submission of each stream that last named it, uploads apart
    uint64_t up_serial = 0;                              // the one it was last sent in, which part of `ups`, and its levels
    size_t up_at = 0;
    uint32_t up_levels = 0;
};
Img img_make(int w, int h, int levels, VkFormat f, VkImageUsageFlags use) {
    Img t;
    t.w = w; t.h = h; t.levels = levels;
    t.depth = f == VK_FORMAT_D32_SFLOAT;
    VkImageCreateInfo c{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    c.imageType = VK_IMAGE_TYPE_2D;
    c.format = f;
    c.extent = {(uint32_t)w, (uint32_t)h, 1};
    c.mipLevels = (uint32_t)levels;
    c.arrayLayers = 1;
    c.samples = VK_SAMPLE_COUNT_1_BIT;
    c.tiling = VK_IMAGE_TILING_OPTIMAL;
    c.usage = use;
    VK(vkCreateImage(dev, &c, nullptr, &t.i));
    VkMemoryRequirements r;
    vkGetImageMemoryRequirements(dev, t.i, &r);
    t.m = mem_get(r);
    VK(vkBindImageMemory(dev, t.i, blocks[(size_t)t.m.block].m, t.m.at));
    VkImageViewCreateInfo v{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    v.image = t.i;
    v.viewType = VK_IMAGE_VIEW_TYPE_2D;
    v.format = f;
    v.subresourceRange = {(VkImageAspectFlags)(t.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), 0, (uint32_t)levels, 0, 1};
    VK(vkCreateImageView(dev, &v, nullptr, &t.v));
    return t;
}
void img_drop(Img& t) {
    vkDestroyImageView(dev, t.v, nullptr);
    vkDestroyImage(dev, t.i, nullptr);
    mem_free(t.m);
    t = Img{};
}

// ---- buffers the processor writes (or reads) ----------------------------------------------------------------
struct Buf { VkBuffer b = VK_NULL_HANDLE; VkDeviceMemory m = VK_NULL_HANDLE; uint8_t* p = nullptr; size_t size = 0; VkDescriptorSet set = VK_NULL_HANDLE, mats = VK_NULL_HANDLE; };
Buf buf_make(size_t size, VkBufferUsageFlags use, bool read = false) {
    Buf b;
    b.size = size;
    VkBufferCreateInfo c{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    c.size = size;
    c.usage = use;
    VK(vkCreateBuffer(dev, &c, nullptr, &b.b));
    VkMemoryRequirements r;
    vkGetBufferMemoryRequirements(dev, b.b, &r);
    VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, r.size, 0};
    a.memoryTypeIndex = mem_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                 read ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT : !unified ? 0 : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    VK(vkAllocateMemory(dev, &a, nullptr, &b.m));
    VK(vkBindBufferMemory(dev, b.b, b.m, 0));
    void* p;
    VK(vkMapMemory(dev, b.m, 0, VK_WHOLE_SIZE, 0, &p));
    b.p = static_cast<uint8_t*>(p);
    return b;
}
void buf_drop(Buf& b) {
    if (b.b) { vkDestroyBuffer(dev, b.b, nullptr); vkFreeMemory(dev, b.m, nullptr); }
    b = Buf{};
}
struct Ring {
    size_t block;
    VkBufferUsageFlags use;
    std::vector<Buf> bufs;
    size_t cur = 0, off = 0;
    void start() { cur = off = 0; }
    bool fits(size_t n, size_t align) const { return cur < bufs.size() && (off + align - 1) / align * align + n <= bufs[cur].size; }
    // room for n bytes at a multiple of align; what is written there is the chip's until the submission is done
    Buf& room(size_t n, size_t align, size_t& at) {
        while (!fits(n, align)) {
            if (cur < bufs.size()) { ++cur; off = 0; }
            if (cur == bufs.size()) bufs.push_back(buf_make(std::max(n, block), use));
        }
        at = (off + align - 1) / align * align;
        off = at + n;
        return bufs[cur];
    }
};

// ---- barriers ------------------------------------------------------------------------------------------
constexpr VkAccessFlags2 WRITES = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;
VkImageMemoryBarrier2 barrier(Img& t, VkImageLayout lay, VkPipelineStageFlags2 st, VkAccessFlags2 ac, bool keep = true) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = t.st; b.srcAccessMask = t.ac & WRITES;
    b.dstStageMask = st; b.dstAccessMask = ac;
    b.oldLayout = keep ? t.lay : VK_IMAGE_LAYOUT_UNDEFINED;
    b.newLayout = lay;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = t.i;
    b.subresourceRange = {(VkImageAspectFlags)(t.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), 0, VK_REMAINING_MIP_LEVELS, 0, 1};
    t.lay = lay; t.st = st; t.ac = ac;
    return b;
}
void barriers(VkCommandBuffer cb, const VkImageMemoryBarrier2* b, size_t n) {
    if (!n) return;
    VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    d.imageMemoryBarrierCount = (uint32_t)n;
    d.pImageMemoryBarriers = b;
    vkCmdPipelineBarrier2(cb, &d);
}
constexpr VkPipelineStageFlags2 FRAG = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, MOVE = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
constexpr VkAccessFlags2 SAMPLED = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
constexpr VkImageLayout READ = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

// ---- textures and framebuffers, by gl.h's names ------------------------------------------------------
constexpr VkFormat RGBA = VK_FORMAT_R8G8B8A8_UNORM, SMALL = VK_FORMAT_R5G6B5_UNORM_PACK16, DEPTH = VK_FORMAT_D32_SFLOAT, BC1 = VK_FORMAT_BC1_RGB_UNORM_BLOCK,
                   BC1A = VK_FORMAT_BC1_RGBA_UNORM_BLOCK, BC2 = VK_FORMAT_BC2_UNORM_BLOCK, BC3 = VK_FORMAT_BC3_UNORM_BLOCK, BC7 = VK_FORMAT_BC7_UNORM_BLOCK;
constexpr VkImageUsageFlags USE_TEXTURE = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
constexpr VkImageUsageFlags USE_TARGET = USE_TEXTURE | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, USE_DEPTH = USE_TEXTURE | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
struct Tex {                                             // the image comes with its first use: only then is it known what for
    Img img;
    int w = 0, h = 0, levels = 0;
    VkFormat f = RGBA;
    VkImageUsageFlags use = 0;
    bool efb = false;                                    // drawn into by the game: its layout is left as it is after a copy
    bool used = false;                                   // the name is taken
};
std::deque<Tex> texs(1);                                 // 0: none
std::vector<GLuint> tex_free;
Tex& tex_of(GLuint name) {
    if (!name || name >= texs.size() || !texs[name].used) die("a texture that does not exist", (long)name);
    return texs[name];
}

struct Area {
    int x0 = 1 << 20, y0 = 1 << 20, x1 = 0, y1 = 0;
    bool some() const { return x1 > x0 && y1 > y0; }
    void add(const Area& a) { if (a.some()) { x0 = std::min(x0, a.x0); y0 = std::min(y0, a.y0); x1 = std::max(x1, a.x1); y1 = std::max(y1, a.y1); } }
    bool operator==(const Area&) const = default;
};
struct Clear { bool col = false, dep = false; Area at; VkClearColorValue color{{0, 0, 0, 1}}; float depth = 1; };
struct Fbo { GLuint col = 0, dep = 0; Clear clear; bool used = false; };      // clear: the next pass begins with it
std::deque<Fbo> fbos(1);                                 // 0: the screen
std::vector<GLuint> fbo_free;

// ---- a submission's own things -------------------------------------------------------------------------
constexpr int WHOLE_SLOTS = 4, SLOTS = 8;                // SLOTS: of the frame's stream when a frame goes in parts
struct SetKey {
    std::array<uint64_t, 16> k{};                        // view and sampler of each map
    bool operator==(const SetKey& o) const { return k == o.k; }
};
struct SetHash { size_t operator()(const SetKey& s) const { uint64_t h = 0; for (uint64_t v : s.k) h = (h ^ v) * 0x9E3779B97F4A7C15ull, h ^= h >> 29; return (size_t)h; } };
// WIIKIT_VKPASS (the sum of): 1: the chip's time for each pass and copy; 2: its vertices and pixels; to see what a pass's time goes into
// (wrong pictures): 4: hardly a pixel of the draws, 8: one triangle of each draw, 16: no new uniforms for a draw. In the log every 10 reports.
const int parts_on = std::getenv("WIIKIT_VKPASS") ? std::atoi(std::getenv("WIIKIT_VKPASS")) : 0;
bool parts_count = false;                                // the chip can count
constexpr uint32_t PARTS = 500;
struct Part { int copy = 0; int w = 0, h = 0; uint32_t draws = 0, verts = 0; };
struct Upload { VkImage i; VkBuffer from; std::vector<VkBufferImageCopy> parts; };
struct Slot {
    VkCommandPool pool;
    VkCommandBuffer up, cb;
    VkQueryPool q, parts_q = VK_NULL_HANDLE, count_q = VK_NULL_HANDLE;
    std::vector<Part> parts;
    uint64_t sent = 0;                                   // its number when it went; 0: not yet
    int kind = 0;
    Ring data{8u << 20, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, {}};
    Ring uni{2u << 20, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, {}};
    Ring ix{2u << 20, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, {}};        // of joined draws
    std::vector<std::pair<Img, uint64_t>> trash;         // and what the screen's stream has sent by then
    std::vector<Buf> old;
    std::vector<VkDescriptorPool> pools;
    size_t pool_now = 0, pool_used = 0;
    std::unordered_map<SetKey, VkDescriptorSet, SetHash> sets;
};
enum { MAIN = 0, SIDE = 1 };
struct Stream {
    Slot slots[SLOTS];
    Slot* s = nullptr;
    int no = 0;
    bool open = false;
    std::atomic<uint64_t> serial{1};                     // of the submission being recorded
    VkSemaphore line = VK_NULL_HANDLE;                   // a timeline: the number of the last one done
} streams[2];
int cur = MAIN;                                          // which one gl.h's functions write to
double chip_ms[3] = {}, chip_all[3] = {};
int main_kind = 0;                                       // what the frame's stream draws now: 0 the frame, 1 the in-between picture
int split = 0;                                           // vkgl_split
uint32_t draws_open = 0;                                 // draws in the open submission
struct Waits { double main, side, acquire, hand, late; int submits, over, shallow; } waits;    // ms, since the last report
struct { double images, copy; uint64_t bytes; } sent_up{};       // the textures', since the last report
double waited_ms = 0;                                    // since vkgl_waited
std::vector<std::pair<uint64_t, uint64_t>> chip_spans;   // when the chip was at work, in its ticks

void wait_for(int which, uint64_t n) {
    VkSemaphoreWaitInfo w{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
    w.semaphoreCount = 1;
    w.pSemaphores = &streams[which].line;
    w.pValues = &n;
    const VkResult r = vkWaitSemaphores(dev, &w, 10000000000ull);
    if (r != VK_SUCCESS) die(r == VK_TIMEOUT ? "the graphics chip does not answer" : "the graphics chip was lost", r);
}

VkDescriptorSetLayout uni_layout, tex_layout, mat_layout, copy_layout;
VkPipelineLayout draw_pl, copy_pl;
VkDescriptorPool fixed_pool;
constexpr uint32_t SETS_A_POOL = 1024;

// ---- the submissions --------------------------------------------------------------------------------------
std::vector<Upload> ups;                                 // of the frame's stream
std::vector<VkImageMemoryBarrier2> ups_before, ups_after;
GLuint pass_fbo = 0;                                     // the framebuffer of the open pass; 0: none is open
bool pass_depth = false;                                 // it has the depth with it
VkglPass coming;                                         // what video.cpp expects of the next pass
bool tex_stale = true, uni_fresh = true;
size_t uni_align = 256;
uint32_t uni_at[2], mat_at;
VkDescriptorSet uni_set = VK_NULL_HANDLE, tex_set = VK_NULL_HANDLE, mat_set = VK_NULL_HANDLE;
constexpr VkDeviceSize XF_REST_BYTES = (GLES_XF_WORDS - VKGL_MATRIX_WORDS) * 4;
VkSemaphore screen_got = VK_NULL_HANDLE, screen_ready = VK_NULL_HANDLE;       // the next submission of the screen's stream waits for / tells

// what the frame's command buffer has bound
struct Bound {
    VkPipeline pipe; VkDescriptorSet uni, tex, mat; uint32_t at[2], mat_at;
    VkBuffer vtx, ix;
    VkViewport view; VkRect2D cut;
    int cull, ztest, zwrite, zfunc, topo, restart;
    const uint32_t* packed;                              // what the general effect was told last
} now;
// The Adreno 740's driver (Pocket 6) forgets with a new pipeline what was told before it, though Vulkan lets it stand: sides that are
// not to be seen were drawn (seen in another game). So all of it is told again. WIIKIT_TELLONCE=1: as before, a test.
const bool tell_once = std::getenv("WIIKIT_TELLONCE") != nullptr;
void states_again() {
    now.cull = now.ztest = now.zwrite = now.zfunc = now.topo = now.restart = -1;
    std::memset(&now.view, 0xFF, sizeof now.view);
    std::memset(&now.cut, 0xFF, sizeof now.cut);
}
void unbind() { std::memset(&now, 0xFF, sizeof now); now.pipe = VK_NULL_HANDLE; now.uni = now.tex = now.mat = VK_NULL_HANDLE; now.vtx = now.ix = VK_NULL_HANDLE; }

// ---- WIIKIT_VKPASS
struct PartSum { double ms = 0; uint64_t draws = 0, verts = 0, n = 0; };
uint32_t passes = 0;
std::map<std::array<int, 5>, PartSum> part_sums;         // kind of submission, copy, w, h, which of these
double part_count[3][6] = {};
uint64_t part_subs[3] = {};
Part part_now;
void part_mark(Slot& s, const Part& p) {                 // after it, outside of every pass
    if (!(parts_on & 1) || s.parts.size() + 1 >= PARTS) return;
    s.parts.push_back(p);
    pen([cb = s.cb, q = s.parts_q, n = (uint32_t)s.parts.size()] { vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, q, n); });
}
void part_begin(Slot& s) {
    s.parts.clear();
    pen([cb = s.cb, q = s.parts_q, count_q = s.count_q] {
        if (parts_on & 1) { vkCmdResetQueryPool(cb, q, 0, PARTS); vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, q, 0); }
        if (parts_count) { vkCmdResetQueryPool(cb, count_q, 0, 1); vkCmdBeginQuery(cb, count_q, 0, 0); }
    });
}
void part_read(Slot& s) {
    const int k = std::clamp(s.kind, 0, 2);
    ++part_subs[k];
    static std::vector<uint64_t> v(PARTS);
    const uint32_t n = (uint32_t)s.parts.size() + 1;
    if ((parts_on & 1) && n > 1 && vkGetQueryPoolResults(dev, s.parts_q, 0, n, n * 8, v.data(), 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
        std::map<std::array<int, 4>, int> seen;
        for (uint32_t i = 1; i < n; ++i) {
            const Part& p = s.parts[i - 1];
            const double ms = v[i] > v[i - 1] ? (double)(v[i] - v[i - 1]) * tick_ns / 1e6 : 0;
            if (ms > 1000) continue;
            PartSum& t = part_sums[{k, p.copy, p.w, p.h, seen[{k, p.copy, p.w, p.h}]++}];
            t.ms += ms; t.draws += p.draws; t.verts += p.verts; ++t.n;
        }
    }
    uint64_t c[6];
    if (parts_count && vkGetQueryPoolResults(dev, s.count_q, 0, 1, sizeof c, c, sizeof c, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
        for (int i = 0; i < 6; ++i) part_count[k][i] += (double)c[i];
}
void part_report() {
    static int calls = 0;
    if (!parts_on || ++calls % 10) return;
    for (int k = 0; k < 2; ++k) {
        const double n = (double)std::max<uint64_t>(1, part_subs[k]);
        double pass = 0, copy = 0;
        for (const auto& [key, t] : part_sums) if (key[0] == k) (key[1] ? copy : pass) += t.ms;
        rt_note("parts: kind %d: %llu submissions, passes %.2f ms, copies %.2f ms; vertices %.0f, primitives %.0f, shaded %.0f, clipped %.0f to %.0f, pixels %.0f", k, (unsigned long long)part_subs[k], pass / n, copy / n,
                part_count[k][0] / n, part_count[k][1] / n, part_count[k][2] / n, part_count[k][3] / n, part_count[k][4] / n, part_count[k][5] / n);
        for (const auto& [key, t] : part_sums)
            if (key[0] == k && t.ms / n > 0.03)
                rt_note("part: %d %s %dx%d no %d: %.2f ms, %.1f draws, %.0f vertices, in %.0f %%", k, key[1] ? ("copy " + std::to_string(key[1] & 15) + (key[1] & 16 ? " half" : "") + (key[1] & 32 ? " depth" : "") + (key[1] & 64 ? " grey" : "") + (key[1] & 128 ? " alpha" : "")).c_str() : "pass", key[2], key[3], key[4], t.ms / n, (double)t.draws / n, (double)t.verts / n, 100.0 * (double)t.n / n);
        part_subs[k] = 0;
        for (double& c : part_count[k]) c = 0;
    }
    part_sums.clear();
}

Slot& begin(int which) {
    Stream& t = streams[which];
    if (t.open) return *t.s;
    Slot* s = t.s = &t.slots[t.no];
    if (s->sent) {
        const auto t0 = Clock::now();
        wait_for(which, s->sent);
        while (handed_in[which].load(std::memory_order_acquire) < s->sent) std::this_thread::yield();
        const double w = ms_since(t0);
        (which == MAIN ? waits.main : waits.side) += w;
        waited_ms += w;
        uint64_t v[2];
        if (vkGetQueryPoolResults(dev, s->q, 0, 2, sizeof v, v, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && v[1] > v[0]) {
            const double ms = (double)(v[1] - v[0]) * tick_ns / 1e6;
            if (ms < 1000) { chip_ms[s->kind] += ms; chip_all[s->kind] += ms; if (g_vperf_on && chip_spans.size() < 4096) chip_spans.emplace_back(v[0], v[1]); }       // the Adreno's clock jumps now and then
        }
        if (parts_on && which == MAIN) part_read(*s);
        s->sent = 0;
    }
    for (auto& [img, side] : s->trash) {
        if (which == MAIN && side) wait_for(SIDE, side);
        img_drop(img);
    }
    s->trash.clear();
    for (Buf& b : s->old) buf_drop(b);
    s->old.clear();
    VK(vkResetCommandPool(dev, s->pool, 0));
    for (size_t i = 0; i < s->pools.size() && i <= s->pool_now; ++i) VK(vkResetDescriptorPool(dev, s->pools[i], 0));
    s->pool_now = s->pool_used = 0;
    s->sets.clear();
    s->data.start(); s->ix.start();
    s->uni.start();
    VkCommandBufferBeginInfo b{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
    VK(vkBeginCommandBuffer(s->up, &b));
    VK(vkBeginCommandBuffer(s->cb, &b));
    vkCmdResetQueryPool(s->up, s->q, 0, 2);
    vkCmdWriteTimestamp2(s->up, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, s->q, 0);
    if (which == MAIN) { pen([] { unbind(); }); tex_stale = uni_fresh = true; if (parts_on) part_begin(*s); }
    t.open = true;
    return *s;
}
void pass_end() {
    if (!pass_fbo) return;
    pen([cb = streams[MAIN].s->cb] { vkCmdEndRendering(cb); });
    pass_fbo = 0;
    if (parts_on) { part_mark(*streams[MAIN].s, part_now); part_now = Part{}; }
}
void send(int which, int kind) {
    Stream& t = streams[which];
    Slot& s = begin(which);
    struct Load { std::vector<Upload> ups; std::vector<VkImageMemoryBarrier2> before, after; } load;
    if (which == MAIN) {
        pass_end();
        load = {std::move(ups), std::move(ups_before), std::move(ups_after)};
        ups.clear(); ups_before.clear(); ups_after.clear();
    }
    VkSemaphore got = VK_NULL_HANDLE;
    if (which == SIDE) got = std::exchange(screen_got, VkSemaphore{VK_NULL_HANDLE});
    pen([which, up = s.up, cb = s.cb, q = s.q, count_q = which == MAIN && parts_count ? s.count_q : VK_NULL_HANDLE, line = t.line, serial = t.serial.load(), got, ready = screen_ready, load = std::move(load)] {
        barriers(up, load.before.data(), load.before.size());
        for (const Upload& u : load.ups)
            vkCmdCopyBufferToImage(up, u.from, u.i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, (uint32_t)u.parts.size(), u.parts.data());
        barriers(up, load.after.data(), load.after.size());
        if (count_q) vkCmdEndQuery(cb, count_q, 0);
        vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, q, 1);
        VK(vkEndCommandBuffer(up));
        VK(vkEndCommandBuffer(cb));
        const VkCommandBufferSubmitInfo c[2] = {{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, up, 0}, {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, cb, 0}};
        VkSemaphoreSubmitInfo first{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO}, tell[2] = {{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO}, {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO}};
        tell[0].semaphore = line; tell[0].value = serial; tell[0].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        VkSubmitInfo2 i{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        i.commandBufferInfoCount = 2;
        i.pCommandBufferInfos = c;
        i.signalSemaphoreInfoCount = 1;
        i.pSignalSemaphoreInfos = tell;
        if (got) {
            first.semaphore = got; first.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
            i.waitSemaphoreInfoCount = 1; i.pWaitSemaphoreInfos = &first;
            tell[1].semaphore = ready; tell[1].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            i.signalSemaphoreInfoCount = 2;
        }
        const auto t0 = Clock::now();
        const VkResult r = vkQueueSubmit2(queue, 1, &i, VK_NULL_HANDLE);
        const uint64_t took = (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t0).count();
        submit_ns += took;
        if (took > submit_most) submit_most = took;
        if (r != VK_SUCCESS) die(r == VK_ERROR_DEVICE_LOST ? "the graphics chip was lost" : "vkQueueSubmit2", r);
        handed_in[which].store(serial, std::memory_order_release);
    });
    ++waits.submits;
    if (which == MAIN) draws_open = 0;
    s.sent = t.serial;
    s.kind = kind;
    t.open = false;
    t.no = (t.no + 1) % (which == MAIN && split ? SLOTS : WHOLE_SLOTS);
    ++t.serial;
}
// Commands for a stream's buffer: the frame's in the pen's order, the screen's at once (the renderer writes that one).
template <class F> void on(VkCommandBuffer cb, F f) { if (streams[MAIN].s && cb == streams[MAIN].s->cb) pen(std::move(f)); else f(); }
// the screen's stream goes to the chip first: what it uses of an open frame has to go before it
void touch(Img& t) {
    if (cur == SIDE && streams[MAIN].open && t.touched[MAIN] == streams[MAIN].serial) send(MAIN, main_kind);
    begin(cur);
    t.touched[cur] = streams[cur].serial;
}
void drop_later(Img& t) {
    if (t.i) begin(MAIN).trash.emplace_back(t, streams[SIDE].serial - 1);
    t = Img{};
    tex_stale = true;
}
// the image, made for this use
Img& ready(Tex& t, VkImageUsageFlags use) {
    if (t.img.i && (t.use & use) != use) drop_later(t.img);
    if (!t.img.i) { t.use = use; t.img = img_make(t.w, t.h, t.levels, t.f, use); tex_stale = true; }
    return t.img;
}

// ---- passes over a framebuffer ----------------------------------------------------------------------------
// only: no draw comes, the pass is for the clear that waits
void pass_begin(GLuint name, bool only) {
    Fbo& f = fbos[name];
    Slot& s = begin(MAIN);
    if (pass_fbo == name) return;
    pass_end();
    Tex &tc = tex_of(f.col), &td = tex_of(f.dep);
    Img &col = ready(tc, USE_TARGET), &dep = ready(td, USE_DEPTH);
    tc.efb = td.efb = true;
    Clear& clear = f.clear;
    const Area all{0, 0, col.w, col.h};
    VkglPass c = coming;
    coming = VkglPass{};
    if (only) { c = VkglPass{}; c.known = true; }
    if (!c.known) { c.test = c.write = c.deep = true; }
    Area a;
    if (!c.known) a = all; else a.add({c.x0, c.y0, c.x1, c.y1});
    if (clear.col || clear.dep) a.add(clear.at);
    if (!a.some()) a = all;
    if (!((clear.col || clear.dep) && a == clear.at)) {      // to the chip's own steps
        a.x0 = std::max(0, a.x0 / 32 * 32); a.y0 = std::max(0, a.y0 / 16 * 16);
        a.x1 = std::min((a.x1 + 31) / 32 * 32, col.w); a.y1 = std::min((a.y1 + 15) / 16 * 16, col.h);
    }
    const bool begins = a == clear.at;
    pass_depth = c.test || clear.dep;
    const bool keeps = c.write || clear.dep;
    VkImageMemoryBarrier2 b[2];
    size_t n = 0;
    b[n++] = barrier(col, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                     VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, !(clear.col && begins && a == all));
    if (pass_depth) b[n++] = barrier(dep, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                                     VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, !(clear.dep && begins && a == all));
    col.touched[MAIN] = dep.touched[MAIN] = streams[MAIN].serial;
    VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO}, d{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    ca.imageView = col.v; ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    ca.loadOp = clear.col && begins ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    ca.clearValue.color = clear.color;
    if (!clear.col && c.over[0] <= a.x0 && c.over[1] <= a.y0 && c.over[2] >= a.x1 && c.over[3] >= a.y1) {      // nothing of it stays: a phone's chip need not load it
        ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        ca.clearValue.color = {{0, 0, 0, 1}};
        ++waits.over;
    }
    d.imageView = dep.v; d.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    d.loadOp = clear.dep && begins ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    if (load_none && pass_depth && !clear.dep && !c.deep && !c.write) { d.loadOp = VK_ATTACHMENT_LOAD_OP_NONE_EXT; ++waits.shallow; }
    d.storeOp = keeps ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_NONE;
    d.clearValue.depthStencil = {clear.depth, 0};
    VkRenderingInfo r{VK_STRUCTURE_TYPE_RENDERING_INFO};
    r.renderArea = {{a.x0, a.y0}, {(uint32_t)(a.x1 - a.x0), (uint32_t)(a.y1 - a.y0)}};
    r.layerCount = 1;
    r.colorAttachmentCount = 1;
    r.pColorAttachments = &ca;
    if (pass_depth) r.pDepthAttachment = &d;
    std::array<VkClearAttachment, 2> k{};
    uint32_t m = 0;
    VkClearRect cr{};
    if ((clear.col || clear.dep) && !begins) {
        if (clear.col) { k[m].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; k[m].colorAttachment = 0; k[m++].clearValue.color = clear.color; }
        if (clear.dep) { k[m].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT; k[m].colorAttachment = 0; k[m++].clearValue.depthStencil = {clear.depth, 0}; }
        cr = {{{clear.at.x0, clear.at.y0}, {(uint32_t)(clear.at.x1 - clear.at.x0), (uint32_t)(clear.at.y1 - clear.at.y0)}}, 0, 1};
    }
    pen([cb = s.cb, before = std::to_array(b), n, r, ca, d, k, m, cr]() mutable {
        barriers(cb, before.data(), n);
        r.pColorAttachments = &ca;
        if (r.pDepthAttachment) r.pDepthAttachment = &d;
        vkCmdBeginRendering(cb, &r);
        if (m) vkCmdClearAttachments(cb, m, k.data(), 1, &cr);
    });
    clear.col = clear.dep = false;
    part_now.w = a.x1 - a.x0; part_now.h = a.y1 - a.y0;
    ++passes;
    pass_fbo = name;
}
// a texture is about to be read or written apart from the draws: what waits for it is done first
void settle(GLuint tex) {
    for (GLuint i = 1; i < fbos.size(); ++i)
        if (Fbo& f = fbos[i]; f.used && (f.clear.col || f.clear.dep) && (f.col == tex || f.dep == tex)) pass_begin(i, true);
    if (cur == MAIN) pass_end();
}

// ---- pictures: the few programs of our own --------------------------------------------------------------------
VkDescriptorPool sets_pool(uint32_t sets, uint32_t images, uint32_t dynamic) {
    VkDescriptorPoolSize n[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, images}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, dynamic}};
    VkDescriptorPoolCreateInfo c{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    c.maxSets = sets;
    c.poolSizeCount = dynamic ? 2 : 1;
    c.pPoolSizes = n;
    VkDescriptorPool p;
    VK(vkCreateDescriptorPool(dev, &c, nullptr, &p));
    return p;
}
VkDescriptorSet set_from(VkDescriptorPool pool, VkDescriptorSetLayout l) {
    VkDescriptorSetAllocateInfo a{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, pool, 1, &l};
    VkDescriptorSet d;
    VK(vkAllocateDescriptorSets(dev, &a, &d));
    return d;
}
// The set with these views and samplers, `n` of them; made once a submission.
VkDescriptorSet images_set(Slot& s, SetKey k, uint32_t n) {
    if (n < 8) k.k[15] = ~0ull;                          // another layout than the draws'
    auto [it, fresh] = s.sets.try_emplace(k);
    if (!fresh) return it->second;
    if (s.pool_used == SETS_A_POOL) { ++s.pool_now; s.pool_used = 0; }
    if (s.pool_now == s.pools.size()) s.pools.push_back(sets_pool(SETS_A_POOL, SETS_A_POOL * 8, 0));
    ++s.pool_used;
    it->second = set_from(s.pools[s.pool_now], n < 8 ? copy_layout : tex_layout);
    VkDescriptorImageInfo i[8];
    for (uint32_t m = 0; m < n; ++m) i[m] = {(VkSampler)k.k[2 * m + 1], (VkImageView)k.k[2 * m], READ};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = it->second;
    w.descriptorCount = n;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = i;
    vkUpdateDescriptorSets(dev, 1, &w, 0, nullptr);
    return it->second;
}

std::unordered_map<uint64_t, VkSampler> samplers;
VkSampler sampler(uint32_t m0, uint32_t m1) {
    m0 &= 0x1FEFF; m1 &= 0xFFFF;                         // wrap, filters, bias; the nearest and farthest level
    const uint64_t key = (uint64_t)m0 << 32 | m1;
    auto it = samplers.find(key);
    if (it != samplers.end()) return it->second;
    static const VkSamplerAddressMode wrap[4] = {VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_REPEAT,
                                                 VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT, VK_SAMPLER_ADDRESS_MODE_REPEAT};
    const uint32_t mf = m0 >> 5 & 7;
    const bool mips = (mf & 3) == 1 || (mf & 3) == 2;
    VkSamplerCreateInfo c{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    c.magFilter = m0 >> 4 & 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    c.minFilter = mf & 4 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    c.mipmapMode = (mf & 3) == 2 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    c.addressModeU = wrap[m0 & 3];
    c.addressModeV = wrap[m0 >> 2 & 3];
    c.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    c.mipLodBias = std::clamp((float)(int8_t)(m0 >> 9 & 0xFF) / 32.0f, -limits.maxSamplerLodBias, limits.maxSamplerLodBias);
    c.minLod = mips ? (float)(m1 & 0xFF) / 16.0f : 0;
    c.maxLod = mips ? std::max(c.minLod, (float)(m1 >> 8 & 0xFF) / 16.0f) : 0.25f;       // no levels: the first, small or large
    VkSampler v;
    VK(vkCreateSampler(dev, &c, nullptr, &v));
    samplers.emplace(key, v);
    return v;
}
constexpr uint32_t SMOOTH = 1u << 4 | 4u << 5;           // linear, clamped, the first level: the screen's

// ---- shaders: gxshader.cpp's text, put into Vulkan's form ------------------------------------------------------
const char* COPY_VS = R"(#version 450
void main() {
    vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";
// video.cpp's COPY_FS, with its uniforms as push constants; and as constants of the pipeline (KIND 1), so that the chip decides
// nothing for each pixel (vkCmdCopyImage for those that are pixel for pixel gains nothing: 0.38 ms for 0.40, 27 Dec; forest boss, Duo: 4.35 ms of copies a picture before, 3.4 so; the same pictures to the bit). One smoothed
// read for four pixels saves only 0.2 ms more and moves 1 % of the pixels by up to 4 of 255: not done.
const char* COPY_FS = R"(#version 450
layout(set = 0, binding = 0) uniform sampler2D efb_color;
layout(set = 0, binding = 1) uniform sampler2D efb_depth;
layout(push_constant) uniform P { ivec4 u_rect; ivec4 u_mode; };
layout(constant_id = 0) const int KIND = 0;
layout(constant_id = 1) const int HALF = 0;
layout(constant_id = 2) const int FMT = 0;
layout(constant_id = 3) const int DEEP = 0;
layout(constant_id = 4) const int GREY = 0;
layout(constant_id = 5) const int ALPHA = 0;
layout(location = 0) out vec4 o;
int halved() { return KIND != 0 ? HALF : u_rect.z; }
int fmt() { return KIND != 0 ? FMT : u_mode.x; }
int deep() { return KIND != 0 ? DEEP : u_mode.y; }
int grey() { return KIND != 0 ? GREY : u_mode.z; }
int alpha() { return KIND != 0 ? ALPHA : u_mode.w; }
bool far() { return KIND == 2 || (KIND == 0 && u_rect.w != 0); }     // a small copy of a large picture: u_rect.w / 256 pixels for one
vec4 src(ivec2 p) {
    if (deep() != 0) {
        uint z = uint(clamp(texelFetch(efb_depth, p, 0).r, 0.0, 1.0) * 16777215.0);
        return vec4(float(z >> 16), float((z >> 8) & 255u), float(z & 255u), 255.0) / 255.0;
    }
    vec4 c = texelFetch(efb_color, p, 0);
    if (alpha() == 0) c.a = 1.0;
    return c;
}
float q(float v, float n) { return floor(v * n + 0.5) / n; }
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    vec4 c;
    if (far()) {                                         // four smoothed reads, sixteen pixels
        float w = float(u_rect.w) / 256.0;
        vec2 one = 1.0 / vec2(textureSize(efb_color, 0)), m = (vec2(u_rect.xy) + gl_FragCoord.xy * w) * one, d = one * w * 0.25;
        c = (textureLod(efb_color, m - d, 0) + textureLod(efb_color, m + d, 0) + textureLod(efb_color, m + vec2(d.x, -d.y), 0) + textureLod(efb_color, m + vec2(-d.x, d.y), 0)) * 0.25;
        if (alpha() == 0) c.a = 1.0;
    } else if (halved() != 0) {
        ivec2 s = u_rect.xy + p * 2;
        c = (src(s) + src(s + ivec2(1, 0)) + src(s + ivec2(0, 1)) + src(s + ivec2(1, 1))) * 0.25;
    } else {
        c = src(u_rect.xy + p);
    }
    float i = (grey() != 0 && deep() == 0) ? clamp(0.257 * c.r + 0.504 * c.g + 0.098 * c.b + 16.0 / 255.0, 0.0, 1.0) : c.r;
    switch (fmt()) {
    case 0: o = vec4(q(i, 15.0)); break;
    case 1: case 8: o = vec4(i); break;
    case 2: o = vec4(vec3(q(i, 15.0)), q(c.a, 15.0)); break;
    case 3: o = deep() != 0 ? vec4(c.ggg, c.r) : vec4(vec3(i), c.a); break;
    case 4: o = vec4(q(c.r, 31.0), q(c.g, 63.0), q(c.b, 31.0), 1.0); break;
    case 5: o = c.a >= 0.875 ? vec4(q(c.r, 31.0), q(c.g, 31.0), q(c.b, 31.0), 1.0)
                             : vec4(q(c.r, 15.0), q(c.g, 15.0), q(c.b, 15.0), q(c.a, 7.0)); break;
    case 7: o = vec4(c.a); break;
    case 9: o = vec4(c.g); break;
    case 10: o = vec4(c.b); break;
    case 11: o = vec4(c.rrr, c.g); break;
    case 12: o = deep() != 0 ? vec4(c.bbb, c.g) : vec4(c.ggg, c.b); break;
    default: o = c; break;
    }
}
)";
const char* CLEAR_FS = R"(#version 450
layout(push_constant) uniform P { vec4 color; };
layout(location = 0) out vec4 o;
void main() { o = color; }
)";
// The picture on the screen: across the viewport, turned as the screen is built in.
const char* SHOW_VS = R"(#version 450
layout(location = 0) out vec2 at;
void main() {
    at = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(at * 2.0 - 1.0, 0.0, 1.0);
}
)";
const char* SHOW_FS = R"(#version 450
layout(set = 0, binding = 0) uniform sampler2D picture;
layout(push_constant) uniform P { vec4 u; vec4 v; };
layout(location = 0) in vec2 at;
layout(location = 0) out vec4 o;
void main() { o = vec4(texture(picture, vec2(dot(u.xyz, vec3(at, 1.0)), dot(v.xyz, vec3(at, 1.0)))).rgb, 1.0); }
)";

void swap(std::string& t, const char* a, const std::string& b) {
    size_t at = t.find(a);
    if (at == std::string::npos) { say("the shaders changed: no %s", a); die("a shader cannot be translated"); }
    t.replace(at, std::strlen(a), b);
}
void swap_all(std::string& t, const std::string& a, const std::string& b) { for (size_t at = 0; (at = t.find(a, at)) != std::string::npos; at += b.size()) t.replace(at, a.size(), b); }
// What the fragment shader does not read is not handed over. An OpenGL driver
// drops it when it links the two; here nobody does.
struct Handed { bool col[2]; bool tc[8]; };
Handed handed(const std::string& fs) {
    Handed h;
    for (int c = 0; c < 2; ++c) {                        // colN beyond the line that makes it
        const std::string n = "col" + std::to_string(c);
        int seen = 0;
        for (size_t at = 0; (at = fs.find(n, at)) != std::string::npos; at += n.size())
            if (!at || (!std::isalnum((unsigned char)fs[at - 1]) && fs[at - 1] != '_')) ++seen;
        h.col[c] = seen > 1;
    }
    for (int k = 0; k < 8; ++k) h.tc[k] = fs.find("v_tc[" + std::to_string(k) + "]", fs.find("void main()")) != std::string::npos;
    return h;
}
std::string vertex_code(std::string t, bool points, const Handed& h) {
    swap(t, "#version 450 core", "#version 450");
    swap(t, "layout(std140, binding = 0) uniform XFMem { uvec4 xf4[0x416]; };",
         "layout(std140, set = 0, binding = 0) uniform XFMem { uvec4 xf4[" + std::to_string((GLES_XF_WORDS - VKGL_MATRIX_WORDS) / 4) + "]; };\n"
         "layout(std140, set = 2, binding = 0) uniform XFMats { vec4 mats[" + std::to_string(VKGL_MATRIX_WORDS / 4) + "]; };\n"
         "vec4 MR(uint a) { return mats[a >> 2]; }\n"
         "vec3 MR3(uint a) { return vec3(mats[a >> 2][a & 3u], mats[(a + 1u) >> 2][(a + 1u) & 3u], mats[(a + 2u) >> 2][(a + 2u) & 3u]); }");
    swap(t, "vec3(dot(R(pm), p), dot(R(pm + 4u), p), dot(R(pm + 8u), p))", "vec3(dot(MR(pm), p), dot(MR(pm + 4u), p), dot(MR(pm + 8u), p))");
    swap(t, "vec3(dot(R3(nm), a_nrm), dot(R3(nm + 3u), a_nrm), dot(R3(nm + 6u), a_nrm))", "vec3(dot(MR3(nm), a_nrm), dot(MR3(nm + 3u), a_nrm), dot(MR3(nm + 6u), a_nrm))");
    swap_all(t, "dot(R(m", "dot(MR(m");
    swap(t, "out vec4 v_col0;", h.col[0] ? "layout(location = 0) out vec4 v_col0;" : "vec4 v_col0;");
    swap(t, "out vec4 v_col1;", h.col[1] ? "layout(location = 1) out vec4 v_col1;" : "vec4 v_col1;");
    std::string outs = "vec3 v_tc[8];", ends;
    for (int k = 0; k < 8; ++k)
        if (h.tc[k]) {
            const std::string n = std::to_string(k);
            outs += "\nlayout(location = " + std::to_string(2 + k) + ") out vec3 o_tc" + n + ";";
            ends += "    o_tc" + n + " = v_tc[" + n + "];\n";
        }
    swap(t, "out vec3 v_tc[8];", outs);
    t.insert(t.rfind('}'), ends);
    if (points) swap(t, "    gl_Position = clip;\n", "    gl_Position = clip;\n    gl_PointSize = 1.0;\n");
    std::string out;                                     // XF memory packed, as on OpenGL ES (gles_shader)
    for (size_t i = 0; i < t.size();) {
        if (t[i] == '0' && i + 1 < t.size() && t[i + 1] == 'x') {
            size_t e = i + 2;
            while (e < t.size() && std::isxdigit((unsigned char)t[e])) ++e;
            if (e < t.size() && t[e] == 'u') {
                const uint32_t a = gles_xf((uint32_t)std::strtoul(t.c_str() + i, nullptr, 16));
                out += std::to_string(a < VKGL_MATRIX_WORDS ? a : a - VKGL_MATRIX_WORDS) + "u";
                i = e + 1;
                continue;
            }
        }
        out += t[i++];
    }
    return out;
}
std::string fragment_code(std::string t, bool dual, const Handed& h) {
    swap(t, "#version 450 core", "#version 450");
    swap(t, "layout(std140, binding = 1)", "layout(std140, set = 0, binding = 1)");
    for (int m = 0; m < 8; ++m) {
        const std::string b = std::to_string(m);
        swap(t, ("layout(binding = " + b + ") uniform sampler2D s" + b).c_str(), "layout(set = 1, binding = " + b + ") uniform sampler2D s" + b);
    }
    swap(t, "in vec4 v_col0;", h.col[0] ? "layout(location = 0) in vec4 v_col0;" : "const vec4 v_col0 = vec4(0.0);");
    swap(t, "in vec4 v_col1;", h.col[1] ? "layout(location = 1) in vec4 v_col1;" : "const vec4 v_col1 = vec4(0.0);");
    std::string ins;
    for (int k = 0; k < 8; ++k)
        if (h.tc[k]) ins += "layout(location = " + std::to_string(2 + k) + ") in vec3 i_tc" + std::to_string(k) + ";\n";
    swap(t, "in vec3 v_tc[8];", ins);
    for (int k = 0; k < 8; ++k) swap_all(t, "v_tc[" + std::to_string(k) + "]", "i_tc" + std::to_string(k));
    if (!dual) {
        swap(t, "layout(location = 0, index = 0) out vec4 o_col;", "layout(location = 0) out vec4 o_col;");
        swap(t, "layout(location = 0, index = 1) out vec4 o_blend;", "vec4 o_blend;");
    }
    return t;
}

// ---- translated shaders, in files that only grow: u64 the text's hash, u32 words, the words ---------------------
struct Kept { int file; long at; uint32_t words; };
std::mutex spv_mx;
std::vector<FILE*> spv_files;
int spv_own = -1;                                        // the one new ones go into
std::unordered_map<uint64_t, Kept> spv_known;
uint64_t text_hash(const std::string& s) { uint64_t h = 0xCBF29CE484222325ull; for (unsigned char c : s) h = (h ^ c) * 0x100000001B3ull; return h; }
void spv_open(const std::string& path, bool own) {
    FILE* f = std::fopen(path.c_str(), own ? "r+b" : "rb");
    if (!f && own) f = std::fopen(path.c_str(), "w+b");
    if (!f) return;
    std::fseek(f, 0, SEEK_END);
    const long size = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    size_t n = 0;
    long whole = 0;
    for (;;) {
        uint64_t h;
        uint32_t words;
        if (std::fread(&h, 8, 1, f) != 1 || std::fread(&words, 4, 1, f) != 1) break;
        const long at = whole + 12;
        if (!words || words > 1u << 20 || at + (long)words * 4 > size) break;        // cut off: written anew from here on
        spv_known.insert_or_assign(h, Kept{(int)spv_files.size(), at, words});      // the later one: it may stand for one that was damaged
        whole = at + (long)words * 4;
        std::fseek(f, whole, SEEK_SET);
        ++n;
    }
    std::fseek(f, whole, SEEK_SET);
    if (own) { spv_own = (int)spv_files.size(); if (whole != size) { std::fclose(f); std::error_code ec; std::filesystem::resize_file(path, (uintmax_t)whole, ec); f = std::fopen(path.c_str(), "r+b"); if (!f) { spv_own = -1; return; } } }
    spv_files.push_back(f);
    say("%zu translated shaders in %s", n, path.c_str());
}
// Whole, as far as its own lengths tell: a file whose end was written while the power went has zeros there, and a driver
// given such a shader may end the program, at every start.
bool spv_whole(const std::vector<uint32_t>& w) {
    if (w.size() < 6 || w[0] != 0x07230203) return false;
    size_t i = 5;
    while (i < w.size() && w[i] >> 16) i += w[i] >> 16;
    return i == w.size() && (w[w.size() - 1] & 0xFFFF) == 56;       // OpFunctionEnd
}
std::vector<uint32_t> translate(const std::string& text, bool fragment) {
    const std::string code = text + "// SPIR-V 1.5\n";   // (the older target writes "discard" as what it is, not as a demotion)
    const uint64_t h = text_hash(code) * 2 + fragment;
    std::unique_lock<std::mutex> lk(spv_mx);
    if (auto it = spv_known.find(h); it != spv_known.end()) {
        std::vector<uint32_t> w(it->second.words);
        FILE* f = spv_files[(size_t)it->second.file];
        if (!std::fseek(f, it->second.at, SEEK_SET) && std::fread(w.data(), 4, w.size(), f) == w.size() && spv_whole(w)) return w;
        say("a stored shader is damaged: translated anew");
        spv_known.erase(it);
    }
    lk.unlock();                                         // a draw does not wait for what the background translates
    static shaderc_compiler_t cc = shaderc_compiler_initialize();
    static shaderc_compile_options_t co = [] {
        auto c = shaderc_compile_options_initialize();
        shaderc_compile_options_set_target_env(c, shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_2);
        shaderc_compile_options_set_optimization_level(c, shaderc_optimization_level_performance);
        return c;
    }();
    auto r = shaderc_compile_into_spv(cc, code.data(), code.size(), fragment ? shaderc_fragment_shader : shaderc_vertex_shader, "gx", "main", co);
    if (shaderc_result_get_compilation_status(r) != shaderc_compilation_status_success) {
        say("%s\n%s", shaderc_result_get_error_message(r), code.c_str());
        die("a shader does not translate");
    }
    const auto* w = reinterpret_cast<const uint32_t*>(shaderc_result_get_bytes(r));
    std::vector<uint32_t> out(w, w + shaderc_result_get_length(r) / 4);
    shaderc_result_release(r);
    lk.lock();
    if (spv_own >= 0 && !spv_known.count(h)) {
        FILE* f = spv_files[(size_t)spv_own];
        std::fseek(f, 0, SEEK_END);
        const long at = std::ftell(f);
        const uint32_t words = (uint32_t)out.size();
        if (std::fwrite(&h, 8, 1, f) == 1 && std::fwrite(&words, 4, 1, f) == 1 && std::fwrite(out.data(), 4, words, f) == words && !std::fflush(f))
            spv_known[h] = {spv_own, at + 12, words};
    }
    return out;
}

// which vertex attributes the translated shader reads (its unused ones are gone, their declarations may not be)
uint32_t attributes(const std::vector<uint32_t>& w) {
    std::unordered_map<uint32_t, uint32_t> at;
    uint32_t mask = 0;
    for (size_t i = 5; i < w.size() && w[i] >> 16; i += w[i] >> 16) {
        const uint32_t op = w[i] & 0xFFFF;
        if (op == 71 && w[i + 2] == 30) at[w[i + 1]] = w[i + 3];                   // OpDecorate .. Location
        else if (op == 61 || op == 65 || op == 66)                                    // OpLoad, OpAccessChain, OpInBoundsAccessChain
            if (auto it = at.find(w[i + 3]); it != at.end()) mask |= 1u << it->second;
    }
    return mask;
}
struct Module { VkShaderModule m = VK_NULL_HANDLE; uint32_t reads = 0; };
Module shader_module(const std::string& text, bool fragment) {
    static std::mutex mx;
    static std::unordered_map<uint64_t, Module> known;
    const uint64_t h = text_hash(text) * 2 + fragment;
    { std::lock_guard<std::mutex> lk(mx); if (auto it = known.find(h); it != known.end()) return it->second; }
    const std::vector<uint32_t> words = translate(text, fragment);
    VkShaderModuleCreateInfo c{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, words.size() * 4, words.data()};
    Module m;
    VK(vkCreateShaderModule(dev, &c, nullptr, &m.m));
    if (!fragment) m.reads = attributes(words);
    std::lock_guard<std::mutex> lk(mx);
    return known.emplace(h, m).first->second;            // (two threads at once: the other's is kept, this one is never freed)
}

// ---- pipelines -----------------------------------------------------------------------------------------------------
constexpr uint32_t PACKED_BYTES = GX_SHADER_PACKED * 4;
struct Program { std::string vs, fs, line; uint32_t packed[GX_SHADER_PACKED] = {}; bool has_packed = false; };
struct PipeKey {
    uint32_t prog; uint8_t cls, small, rgb, a, mode, sf, df, op;           // small: 1 the vertices, 2 a pass without depth; mode: 0 none, 1 blend, 2 subtract, 3 logic
    bool operator==(const PipeKey& o) const { return !std::memcmp(this, &o, sizeof o); }
};
static_assert(sizeof(PipeKey) == 12);
// Neither colour nor alpha written: nothing to blend. The picture is the same without, and the Adreno 740's driver (Pocket 6) stops
// answering for good at such a draw if it blends by a second colour, discards pixels and writes the depth (seen in another game).
void nothing_to_blend(PipeKey& k) { if (!k.rgb && !k.a) k.mode = k.sf = k.df = k.op = 0; }
// A draw that writes the depth and no colours: the Adreno 740's driver (Pocket 6) does not keep it in its place among the others, and what
// is drawn after it on the same depth misses it in blocks of pixels (figures that fade, drawn twice: the tavern's dialogue, 1 Jan 2027). If it
// writes the colours that are there already, it is right. Asked for on Qualcomm's chips; WIIKIT_VKDARK=0 never, 1 on every chip (tests).
bool dark_writes = false;
struct PipeHash { size_t operator()(const PipeKey& k) const { uint64_t a = 0; uint32_t b; std::memcpy(&a, &k, 8); std::memcpy(&b, (const char*)&k + 8, 4); a = (a ^ (uint64_t)b << 17) * 0x9E3779B97F4A7C15ull; return (size_t)(a ^ a >> 31); } };
std::mutex pipe_mx;                                      // all of these
std::condition_variable pipe_cv;
std::deque<Program> programs(1);                         // 0: the general effect (vkgl_general)
int general_way = 1;                                     // WIIKIT_VKGENERAL: 0 never, 1 while the exact pipeline is being made, 2 always (tests)
std::atomic<uint32_t> general_draws{0};                  // since the last report
std::unordered_map<std::string, uint32_t> by_source;
struct Pipe { std::atomic<VkPipeline> p{VK_NULL_HANDLE}; bool taken = false; };             // taken: somebody makes it
using PipeAt = std::pair<const PipeKey, Pipe>;           // (an entry stays where it is)
std::unordered_map<PipeKey, Pipe, PipeHash> pipes;
std::unordered_set<std::string> pipe_listed;
std::string pipe_list;                                   // the file new ones are written to
bool lists_done = true;                                  // the lists are read: what is in none of them is known
std::vector<std::string> list_late;
std::atomic<int> made_waiting{0};                        // pipelines a draw had to wait for
std::atomic<uint32_t> made_new{0};                       // since the driver's cache was written

bool is_dual(const PipeKey& k) {
    auto two = [](uint8_t f) { return f == VK_BLEND_FACTOR_SRC1_COLOR || f == VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR || f == VK_BLEND_FACTOR_SRC1_ALPHA || f == VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA; };
    return k.mode == 1 && (two(k.sf) || two(k.df));
}
VkPipeline pipe_make(VkShaderModule vs, VkShaderModule fs, VkPipelineLayout pl, const VkPipelineVertexInputStateCreateInfo& vi, VkPrimitiveTopology topo,
                     const VkPipelineColorBlendAttachmentState& ba, int logic, bool depth, VkFormat f = RGBA, const VkSpecializationInfo* fixed = nullptr) {
    VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT; st[0].module = vs; st[0].pName = "main";
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[1].module = fs; st[1].pName = "main"; st[1].pSpecializationInfo = fixed;
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = topo;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.lineWidth = 1;
    rs.frontFace = VK_FRONT_FACE_CLOCKWISE;              // OpenGL's counter-clockwise on the same rows, its y counted up
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.logicOpEnable = logic >= 0;
    cb.logicOp = (VkLogicOp)std::max(0, logic);
    cb.attachmentCount = 1;
    cb.pAttachments = &ba;
    static const VkDynamicState all[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
                                         VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP, VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,
                                         VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE};
    VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = (uint32_t)std::size(all);
    dy.pDynamicStates = all;
    VkPipelineRenderingCreateInfo r{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    r.colorAttachmentCount = 1;
    r.pColorAttachmentFormats = &f;
    if (depth) r.depthAttachmentFormat = DEPTH;
    VkGraphicsPipelineCreateInfo c{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &r};
    c.stageCount = 2; c.pStages = st;
    c.pVertexInputState = &vi; c.pInputAssemblyState = &ia; c.pViewportState = &vp; c.pRasterizationState = &rs;
    c.pMultisampleState = &ms; c.pDepthStencilState = &ds; c.pColorBlendState = &cb; c.pDynamicState = &dy;
    c.layout = pl;
    VkPipeline p;
    VK(vkCreateGraphicsPipelines(dev, pipe_cache, 1, &c, nullptr, &p));
    ++made_new;
    return p;
}
VkPipeline gx_pipe(const PipeKey& k, const std::string& vs, const std::string& fs) {
    const bool points = k.cls == 0, small = k.small & 1;
    const Handed h = handed(fs);
    const Module v = shader_module(vertex_code(vs, points, h), false), f = shader_module(fragment_code(fs, is_dual(k), h), true);
    // what a small vertex has not reads as 0: from a buffer that does not move on
    const VkVertexInputBindingDescription bind[2] = {{0, small ? (uint32_t)sizeof(SVtx) : (uint32_t)sizeof(GVtx), VK_VERTEX_INPUT_RATE_VERTEX},
                                                     {1, 0, VK_VERTEX_INPUT_RATE_INSTANCE}};
    constexpr VkFormat F3 = VK_FORMAT_R32G32B32_SFLOAT, F4 = VK_FORMAT_R32G32B32A32_SFLOAT, U4 = VK_FORMAT_R8G8B8A8_UINT;
    static const VkVertexInputAttributeDescription big[] = {
        {0, 0, F3, offsetof(GVtx, pos)}, {1, 0, F3, offsetof(GVtx, nrm)}, {2, 0, F3, offsetof(GVtx, bin)}, {3, 0, F3, offsetof(GVtx, tan)},
        {4, 0, RGBA, offsetof(GVtx, col)}, {5, 0, RGBA, offsetof(GVtx, col) + 4}, {6, 0, F4, offsetof(GVtx, tc)}, {7, 0, F4, offsetof(GVtx, tc) + 16},
        {8, 0, F4, offsetof(GVtx, tc) + 32}, {9, 0, F4, offsetof(GVtx, tc) + 48}, {10, 0, U4, offsetof(GVtx, mtx)}, {11, 0, U4, offsetof(GVtx, mtx) + 4},
        {12, 0, U4, offsetof(GVtx, mtx) + 8}};
    static const VkVertexInputAttributeDescription little[] = {
        {0, 0, F3, offsetof(SVtx, pos)}, {1, 0, F3, offsetof(SVtx, nrm)}, {2, 1, F3, 0}, {3, 1, F3, 0},
        {4, 0, RGBA, offsetof(SVtx, col)}, {5, 0, RGBA, offsetof(SVtx, col) + 4}, {6, 0, F4, offsetof(SVtx, tc)}, {7, 1, F4, 0},
        {8, 1, F4, 0}, {9, 1, F4, 0}, {10, 0, U4, offsetof(SVtx, mtx)}, {11, 0, U4, offsetof(SVtx, mtx) + 4}, {12, 0, U4, offsetof(SVtx, mtx) + 8}};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount = small ? 2 : 1;
    vi.pVertexBindingDescriptions = bind;
    VkVertexInputAttributeDescription read[13];
    uint32_t nread = 0;
    for (int i = 0; i < 13; ++i) if (v.reads >> i & 1) read[nread++] = (small ? little : big)[i];
    vi.vertexAttributeDescriptionCount = nread;
    vi.pVertexAttributeDescriptions = read;
    VkPipelineColorBlendAttachmentState ba{};
    ba.colorWriteMask = (k.rgb ? VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT : 0) | (k.a ? VK_COLOR_COMPONENT_A_BIT : 0);
    if (k.mode == 1 || k.mode == 2) {
        ba.blendEnable = VK_TRUE;
        ba.srcColorBlendFactor = ba.srcAlphaBlendFactor = (VkBlendFactor)k.sf;
        ba.dstColorBlendFactor = ba.dstAlphaBlendFactor = (VkBlendFactor)k.df;
        ba.colorBlendOp = ba.alphaBlendOp = k.mode == 2 ? VK_BLEND_OP_REVERSE_SUBTRACT : VK_BLEND_OP_ADD;
    }
    if (dark_writes && !k.rgb && !k.a) {
        ba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        ba.blendEnable = VK_TRUE;
        ba.srcColorBlendFactor = ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        ba.dstColorBlendFactor = ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        ba.colorBlendOp = ba.alphaBlendOp = VK_BLEND_OP_ADD;
    }
    static const VkPrimitiveTopology topo[3] = {VK_PRIMITIVE_TOPOLOGY_POINT_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    return pipe_make(v.m, f.m, draw_pl, vi, topo[k.cls], ba, k.mode == 3 ? k.op : -1, !(k.small & 2));
}
std::string pipe_line(const PipeKey& k, const std::string& line) {
    char b[64];
    std::snprintf(b, sizeof b, "|%u %u %u %u %u %u %u %u", k.cls, k.small, k.rgb, k.a, k.mode, k.sf, k.df, k.op);
    return line + b;
}
void list_write(const std::string& line) {               // (under pipe_mx)
    if (!pipe_listed.insert(line).second || pipe_list.empty()) return;
    if (FILE* f = std::fopen(pipe_list.c_str(), "ab")) { std::fprintf(f, "%s\n", line.c_str()); std::fclose(f); }
}
// One pipeline made, by whoever has taken it; the driver compiles it, 30 to 90 ms on the Duo.
void pipe_build(PipeAt& e, bool listed) {
    const Program* p;
    { std::lock_guard<std::mutex> lk(pipe_mx); p = &programs[e.first.prog]; }                // (a deque's stay too)
    auto t0 = Clock::now();
    const VkPipeline made = gx_pipe(e.first, p->vs, p->fs);
    if (double ms = ms_since(t0); g_vperf_on && !listed && ms >= 20) rt_note("vulkan: a pipeline made in %.1f ms that no list had", ms);
    { std::lock_guard<std::mutex> lk(pipe_mx); e.second.p.store(made, std::memory_order_release); }
    pipe_cv.notify_all();
}
// One of the lists. False: a draw had it made before.
bool pipe_listed_one(const PipeKey& k) {
    std::unique_lock<std::mutex> lk(pipe_mx);
    PipeAt& e = *pipes.try_emplace(k).first;
    if (std::exchange(e.second.taken, true)) return false;
    lk.unlock();
    pipe_build(e, true);
    return true;
}
// A draw's. One that is not there yet is ordered, and the renderer goes on: a new place needs several dozen in its first
// frames, and three threads make them side by side. Only the pen waits, when it comes to a draw whose pipeline is not
// ready - and then makes it itself, if nobody has begun.
std::deque<PipeAt*> pipe_orders;
std::condition_variable pipe_order_cv;
void pipe_crew() {
#ifdef __ANDROID__
    pthread_setname_np(pthread_self(), "pipelines");
#endif
    std::unique_lock<std::mutex> lk(pipe_mx);
    for (;;) {
        pipe_order_cv.wait(lk, [] { return !pipe_orders.empty(); });
        PipeAt& e = *pipe_orders.front();
        pipe_orders.pop_front();
        if (std::exchange(e.second.taken, true)) continue;
        lk.unlock();
        pipe_build(e, !e.first.prog);
        lk.lock();
    }
}
PipeAt* pipe_for(const PipeKey& k) {
    std::unique_lock<std::mutex> lk(pipe_mx);
    auto [it, fresh] = pipes.try_emplace(k);
    PipeAt& e = *it;
    if (e.second.p.load(std::memory_order_relaxed)) return &e;
    ++made_waiting;
    if (!fresh) return &e;                               // being made
    if (const Program& p = programs[k.prog]; !p.line.empty()) {
        if (lists_done) list_write(pipe_line(k, p.line)); else list_late.push_back(pipe_line(k, p.line));
    }
    static int crew = 0;
    for (; crew < 3; ++crew) std::thread(pipe_crew).detach();
    pipe_orders.push_back(&e);
    lk.unlock();
    pipe_order_cv.notify_one();
    return &e;
}
// The general effect's in the same state, and the registers it is to draw with. One nobody has asked for yet is ordered,
// for the next time.
PipeAt* pipe_general(PipeKey k, const uint32_t*& packed) {
    std::unique_lock<std::mutex> lk(pipe_mx);
    const Program& p = programs[k.prog];
    if (programs[0].vs.empty() || !p.has_packed) return nullptr;
    packed = p.packed;                                   // (stays where it is)
    k.prog = 0;
    auto [it, fresh] = pipes.try_emplace(k);
    PipeAt* const e = &*it;
    if (fresh) { pipe_orders.push_back(e); lk.unlock(); pipe_order_cv.notify_one(); }
    return e;
}
[[gnu::noinline]] VkPipeline pipe_wait(PipeAt& e) {
    auto t0 = Clock::now();
    std::unique_lock<std::mutex> lk(pipe_mx);
    if (!std::exchange(e.second.taken, true)) {
        lk.unlock();
        pipe_build(e, false);
    } else pipe_cv.wait(lk, [&] { return e.second.p.load(std::memory_order_relaxed) != VK_NULL_HANDLE; });
    if (double ms = ms_since(t0); g_vperf_on && ms >= 5) rt_note("vulkan: the pen waited %.1f ms for a pipeline", ms);
    return e.second.p.load(std::memory_order_acquire);
}
uint32_t program_of(const std::string& vs, const std::string& fs, const std::string& line, const uint32_t* packed = nullptr) {        // (under pipe_mx)
    auto [it, fresh] = by_source.try_emplace(vs + '\0' + fs, (uint32_t)programs.size());
    if (fresh) programs.push_back({vs, fs, line});
    else if (programs[it->second].line.empty()) programs[it->second].line = line;
    if (Program& p = programs[it->second]; packed && !p.has_packed) { std::memcpy(p.packed, packed, sizeof p.packed); p.has_packed = true; }
    return it->second;
}

// ---- the background work: the lists' shaders and pipelines, and the driver's cache -----------------------------------
std::atomic<bool> held{false};
std::string cache_file;
void cache_save() {
    static std::mutex mx;
    std::lock_guard<std::mutex> lk(mx);
    if (cache_file.empty() || !made_new.exchange(0)) return;
    size_t n = 0;
    if (vkGetPipelineCacheData(dev, pipe_cache, &n, nullptr) != VK_SUCCESS || !n) return;
    std::vector<uint8_t> d(n);
    if (vkGetPipelineCacheData(dev, pipe_cache, &n, d.data()) < 0) return;
    const std::string part = cache_file + ".new";
    if (FILE* f = std::fopen(part.c_str(), "wb")) {
        const bool all = std::fwrite(d.data(), 1, n, f) == n;
        std::error_code ec;
        if (!std::fclose(f) && all) std::filesystem::rename(part, cache_file, ec);
        if (!all || ec) std::filesystem::remove(part, ec);
    }
}
std::vector<std::string> lines_of(const std::string& path) {
    std::vector<std::string> out;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return out;
    std::string text;
    char buf[65536];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) text.append(buf, n);
    std::fclose(f);
    for (size_t at = 0; at < text.size();) {
        const size_t end = std::min(text.find('\n', at), text.size());
        std::string l = text.substr(at, end - at);
        at = end + 1;
        if (!l.empty() && l.back() == '\r') l.pop_back();
        if (!l.empty() && l[0] != '#') out.push_back(std::move(l));
    }
    return out;
}
using Source = bool (*)(const std::string&, std::string&, std::string&);
// a program's shaders into the files, whatever state it is drawn in
void translate_all(const std::string& vs, const std::string& fs) {
    const Handed h = handed(fs);
    translate(vertex_code(vs, false, h), false);
    translate(fragment_code(fs, false, h), true);
}
void worker(std::vector<std::string> lists, Source source) {
    SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_LOW);
    auto t0 = Clock::now();
    std::vector<std::string> with, without;              // a pipeline; a program alone
    for (const std::string& path : lists)
        for (std::string& l : lines_of(path)) {
            if (l.find('|') == std::string::npos) { without.push_back(std::move(l)); continue; }
            std::lock_guard<std::mutex> lk(pipe_mx);
            if (pipe_listed.insert(l).second) with.push_back(std::move(l));
        }
    {
        std::lock_guard<std::mutex> lk(pipe_mx);
        lists_done = true;
        for (const std::string& l : list_late) list_write(l);
        list_late.clear();
    }
    size_t made = 0, bad = 0;
    std::string vs, fs;
    auto hold = [] { while (held) SDL_Delay(100); };
    auto key_of = [](const std::string& l, PipeKey& k) {
        unsigned v[8];
        if (std::sscanf(l.c_str() + l.find('|'), "|%u %u %u %u %u %u %u %u", v, v + 1, v + 2, v + 3, v + 4, v + 5, v + 6, v + 7) != 8 || v[0] > 2) return false;
        k = PipeKey{0, (uint8_t)v[0], (uint8_t)v[1], (uint8_t)v[2], (uint8_t)v[3], (uint8_t)v[4], (uint8_t)v[5], (uint8_t)v[6], (uint8_t)v[7]};
        nothing_to_blend(k);
        return true;
    };
    auto drawable = [](const PipeKey& k) { return !(k.mode == 3 && !has_logic) && !(is_dual(k) && !has_dual); };
    const bool general = general_way && [] { std::lock_guard<std::mutex> lk(pipe_mx); return !programs[0].vs.empty(); }();
    if (general) {                                       // the general effect in every state the lists know: first of all
        std::unordered_set<PipeKey, PipeHash> states;
        PipeKey k;
        for (const std::string& l : with) if (key_of(l, k) && drawable(k) && states.insert(k).second) { hold(); pipe_listed_one(k); }
        say("the general effect in %zu states ready after %.1f s", states.size(), ms_since(t0) / 1000);
    }
    for (const std::string& l : with) {
        hold();
        const size_t bar = l.find('|');
        const std::string line = l.substr(0, bar);
        PipeKey k;
        if (!key_of(l, k) || !source(line, vs, fs)) { ++bad; continue; }
        if (!drawable(k)) continue;                      // from another chip
        { std::lock_guard<std::mutex> lk(pipe_mx); k.prog = program_of(vs, fs, line); }
        pipe_listed_one(k);
        ++made;
    }
    say("%zu pipelines of the lists ready after %.1f s%s", made, ms_since(t0) / 1000, bad ? (", " + std::to_string(bad) + " lines not understood").c_str() : "");
    cache_save();
    size_t n = 0;
    for (const std::string& l : without) { hold(); if (source(l, vs, fs)) { translate_all(vs, fs); ++n; } }
    if (n) say("%zu listed programs translated after %.1f s", n, ms_since(t0) / 1000);
    for (;;) { SDL_Delay(15000); if (!held) cache_save(); }                            // an app may be ended without a word
}

// ---- draws of our own: all their state anew, and in the frame's buffer the next GX draw's too (unbind) ------------------------------------------
Img dummy;                                               // black: what OpenGL reads where no texture is
Buf quad_ix, zeros;
const VkPipelineVertexInputStateCreateInfo NO_VERTICES{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
void plain_draw(VkCommandBuffer cb, VkPipeline p, const VkViewport& v, const VkRect2D& r) {
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    vkCmdSetViewport(cb, 0, 1, &v);
    vkCmdSetScissor(cb, 0, 1, &r);
    vkCmdSetCullMode(cb, VK_CULL_MODE_NONE);
    vkCmdSetDepthTestEnable(cb, VK_FALSE);
    vkCmdSetDepthWriteEnable(cb, VK_FALSE);
    vkCmdSetDepthCompareOp(cb, VK_COMPARE_OP_ALWAYS);
    vkCmdSetPrimitiveTopology(cb, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
    vkCmdSetPrimitiveRestartEnable(cb, VK_FALSE);
    vkCmdDraw(cb, 3, 1, 0, 0);
}
void begin_plain(VkCommandBuffer cb, VkImageView v, int w, int h, VkAttachmentLoadOp load) {
    VkRenderingAttachmentInfo c{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    c.imageView = v; c.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    c.loadOp = load; c.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    c.clearValue.color = {{0, 0, 0, 1}};
    VkRenderingInfo r{VK_STRUCTURE_TYPE_RENDERING_INFO};
    r.renderArea.extent = {(uint32_t)w, (uint32_t)h};
    r.layerCount = 1;
    r.colorAttachmentCount = 1;
    r.pColorAttachments = &c;
    vkCmdBeginRendering(cb, &r);
}
VkImageMemoryBarrier2 to_read(Img& t) { return barrier(t, READ, FRAG, SAMPLED); }
void settled(VkCommandBuffer cb, Tex& t) { if (!t.efb && t.img.lay != READ) { auto b = to_read(t.img); on(cb, [=] { barriers(cb, &b, 1); }); } }

// ---- the screen -----------------------------------------------------------------------------------------------------
SDL_Window* window = nullptr;
bool at_second = false;                                  // the two have changed places (change_places): on Android the window is no window of SDL's then
int second_w = 0, second_h = 0;
VkSurfaceKHR surface = VK_NULL_HANDLE;
VkSwapchainKHR chain = VK_NULL_HANDLE;
VkFormat chain_format = VK_FORMAT_UNDEFINED;
VkSurfaceTransformFlagBitsKHR turned = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
int chain_w = 0, chain_h = 0;                            // as the player holds it; the images may lie turned
bool chain_old = false;                                  // made anew before the next picture
VkSurfaceCapabilitiesKHR chain_caps;                     // as it was made for
struct Face { VkImage i; VkImageView v; VkSemaphore ready; };
std::vector<Face> faces;
VkSemaphore got[SLOTS];
struct Shown { GLuint tex = 0; int x = 0, y = 0, w = 0, h = 0, ww = 0, wh = 0; } shown;
Img shot;                                                // the screen drawn once more, to be read back
PFN_vkGetInstanceProcAddr get_proc = nullptr;
bool asleep = false;

// Handing a picture over takes the Adreno up to 4 ms while the chip is busy: it waits there for the chip. On a thread and a
// queue of its own the renderer goes on meanwhile. One picture of each screen at a time, in the order they were drawn; whoever touches
// a swapchain waits for that screen's (hand_wait), whoever waits for the whole device for both (hand_rest): then nothing is under way.
struct Hand {
    struct Job { VkSwapchainKHR chain; VkSemaphore ready; uint32_t image; bool second; };
    std::mutex mx;
    std::condition_variable cv;
    bool started = false, busy[2] = {};                  // the first screen's, the second's
    std::deque<Job> jobs;
    int go = 0;                                          // of the jobs, how many of the submissions they wait for have been handed in
    VkResult said[2] = {VK_SUCCESS, VK_SUCCESS};         // of the last one, until it is looked at
    double ms = 0;
} hand;
bool hand_apart = true;                                  // vkgl_apart
VkResult hand_over(VkQueue q, const VkSwapchainKHR& c, const VkSemaphore& ready, uint32_t image) {
    VkPresentInfoKHR p{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    p.waitSemaphoreCount = 1;
    p.pWaitSemaphores = &ready;
    p.swapchainCount = 1;
    p.pSwapchains = &c;
    p.pImageIndices = &image;
    return vkQueuePresentKHR(q, &p);
}
void hand_thread() {
    std::unique_lock<std::mutex> lk(hand.mx);
    for (;;) {
        hand.cv.wait(lk, [] { return hand.go > 0; });
        const Hand::Job j = hand.jobs.front();
        hand.jobs.pop_front();
        --hand.go;
        lk.unlock();
        const auto t0 = Clock::now();
        const VkResult r = hand_over(queue_hand, j.chain, j.ready, j.image);
        const double ms = ms_since(t0);
        lk.lock();
        hand.said[j.second] = r;
        hand.ms += ms;
        hand.busy[j.second] = false;
        hand.cv.notify_all();
    }
}
void hand_start(VkSemaphore ready, uint32_t image) {
    {
        std::lock_guard<std::mutex> lk(hand.mx);
        if (!hand.started) { hand.started = true; std::thread(hand_thread).detach(); }
        hand.jobs.push_back({chain, ready, image, at_second});
        hand.busy[at_second] = true;
    }
    pen([] { std::lock_guard<std::mutex> lk(hand.mx); ++hand.go; hand.cv.notify_all(); });
}
VkResult hand_wait() {                                   // what the last one of the screen in hand said, once
    std::unique_lock<std::mutex> lk(hand.mx);
    if (hand.busy[at_second]) {
        const auto t0 = Clock::now();
        hand.cv.wait(lk, [] { return !hand.busy[at_second]; });
        const double w = ms_since(t0);
        waits.late += w;
        waited_ms += w;
    }
    waits.hand += std::exchange(hand.ms, 0.0);
    return std::exchange(hand.said[at_second], VK_SUCCESS);
}
void hand_rest() {                                       // nothing of either screen is under way
    std::unique_lock<std::mutex> lk(hand.mx);
    hand.cv.wait(lk, [] { return !hand.busy[0] && !hand.busy[1]; });
}

bool sideways(VkSurfaceTransformFlagBitsKHR t) { return t == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR || t == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR; }
void chain_drop() {
    if (!chain && faces.empty()) return;
    pen_wait();
    hand_wait();
    hand_rest();
    vkDeviceWaitIdle(dev);
    for (Face& f : faces) { vkDestroyImageView(dev, f.v, nullptr); vkDestroySemaphore(dev, f.ready, nullptr); }
    faces.clear();
    if (chain) vkDestroySwapchainKHR(dev, chain, nullptr);
    chain = VK_NULL_HANDLE;
}
void surface_drop() {
    chain_drop();
    if (surface) vkDestroySurfaceKHR(inst, surface, nullptr);
    surface = VK_NULL_HANDLE;
}
bool surface_make() {
    if (surface) return true;
#ifdef __ANDROID__
    if (at_second) {
        static const auto make = (PFN_vkCreateAndroidSurfaceKHR)get_proc(inst, "vkCreateAndroidSurfaceKHR");
        VkAndroidSurfaceCreateInfoKHR i{VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR};
        i.window = reinterpret_cast<ANativeWindow*>(window);
        if (!window || !make || make(inst, &i, nullptr, &surface) != VK_SUCCESS) { surface = VK_NULL_HANDLE; return false; }
    } else
#endif
    if (!window || !SDL_Vulkan_CreateSurface(window, inst, nullptr, &surface)) { surface = VK_NULL_HANDLE; return false; }
    VkBool32 ok = VK_FALSE;
    if (vkGetPhysicalDeviceSurfaceSupportKHR(phys, family, surface, &ok) != VK_SUCCESS || !ok) { surface_drop(); return false; }
    return true;
}
bool chain_make() {
    if (!surface_make()) return false;
    VkSurfaceCapabilitiesKHR c;
    VkResult r = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(phys, surface, &c);
    if (r != VK_SUCCESS) { surface_drop(); return false; }
    int ww = second_w, wh = second_h;
    if (!at_second) SDL_GetWindowSizeInPixels(window, &ww, &wh);
    if (c.currentExtent.width != 0xFFFFFFFFu) { ww = (int)c.currentExtent.width; wh = (int)c.currentExtent.height; }
    if (ww <= 0 || wh <= 0) return false;                // minimised
    pen_wait();
    hand_wait();
    hand_rest();
    vkDeviceWaitIdle(dev);
    VkFormat f = VK_FORMAT_UNDEFINED;
    VkColorSpaceKHR space = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    uint32_t n = 64;
    VkSurfaceFormatKHR all[64];
    vkGetPhysicalDeviceSurfaceFormatsKHR(phys, surface, &n, all);
    for (VkFormat want : {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM})
        for (uint32_t i = 0; i < n && !f; ++i) if (all[i].format == want && all[i].colorSpace == space) f = want;
    if (!f) { if (!n) return false; f = all[0].format; space = all[0].colorSpace; }
    // VI paces the pictures: none waits for the screen's own rhythm if that can be had
    n = 16;
    VkPresentModeKHR modes[16], mode = VK_PRESENT_MODE_FIFO_KHR;
    vkGetPhysicalDeviceSurfacePresentModesKHR(phys, surface, &n, modes);
    for (VkPresentModeKHR want : {VK_PRESENT_MODE_IMMEDIATE_KHR, VK_PRESENT_MODE_MAILBOX_KHR})
        for (uint32_t i = 0; i < n; ++i) if (modes[i] == want) mode = want;
    // drawn as the screen is built in, so that nobody has to turn the picture afterwards
    turned = c.currentTransform == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR || c.currentTransform == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR ||
             c.currentTransform == VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR ? c.currentTransform : VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    VkSwapchainCreateInfoKHR i{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    i.surface = surface;
    i.minImageCount = std::max(c.minImageCount + 1, mode == VK_PRESENT_MODE_MAILBOX_KHR ? 4u : 3u);
    if (c.maxImageCount) i.minImageCount = std::min(i.minImageCount, c.maxImageCount);
    i.imageFormat = f;
    i.imageColorSpace = space;
    i.imageExtent = sideways(turned) ? VkExtent2D{(uint32_t)wh, (uint32_t)ww} : VkExtent2D{(uint32_t)ww, (uint32_t)wh};
    i.imageArrayLayers = 1;
    i.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    i.preTransform = c.supportedTransforms & turned ? turned : c.currentTransform;
    i.compositeAlpha = c.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    i.presentMode = mode;
    i.clipped = VK_TRUE;
    i.oldSwapchain = chain;
    VkSwapchainKHR fresh = VK_NULL_HANDLE;
    r = vkCreateSwapchainKHR(dev, &i, nullptr, &fresh);
    chain_drop();
    if (r != VK_SUCCESS) { say("no swapchain (%d)", (int)r); surface_drop(); return false; }
    chain = fresh;
    n = 0;
    VK(vkGetSwapchainImagesKHR(dev, chain, &n, nullptr));
    std::vector<VkImage> im(n);
    VK(vkGetSwapchainImagesKHR(dev, chain, &n, im.data()));
    for (VkImage x : im) {
        Face a{x, VK_NULL_HANDLE, VK_NULL_HANDLE};
        VkImageViewCreateInfo v{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        v.image = x;
        v.viewType = VK_IMAGE_VIEW_TYPE_2D;
        v.format = f;
        v.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VK(vkCreateImageView(dev, &v, nullptr, &a.v));
        VkSemaphoreCreateInfo s{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VK(vkCreateSemaphore(dev, &s, nullptr, &a.ready));
        faces.push_back(a);
    }
    chain_format = f;
    chain_caps = c;
    chain_w = ww; chain_h = wh;
    chain_old = false;
    say("the screen: %d x %d, %zu images, format %d, turned %d, mode %s", ww, wh, faces.size(), (int)f, (int)turned,
        mode == VK_PRESENT_MODE_MAILBOX_KHR ? "mailbox" : mode == VK_PRESENT_MODE_IMMEDIATE_KHR ? "immediate" : "fifo");
    return true;
}
// "suboptimal": made anew only if the surface is another than it was made for
void chain_check() {
    VkSurfaceCapabilitiesKHR c;
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(phys, surface, &c) != VK_SUCCESS) return;
    if (c.currentTransform != chain_caps.currentTransform || c.currentExtent.width != chain_caps.currentExtent.width || c.currentExtent.height != chain_caps.currentExtent.height) chain_old = true;
}
// `shown` into an image of tw x th as the player sees it; flip: the bottom row first, as OpenGL reads a window
void show(VkCommandBuffer cb, VkImageView to, VkFormat f, int tw, int th, VkSurfaceTransformFlagBitsKHR turn, bool flip) {
    const int W = sideways(turn) ? th : tw, H = sideways(turn) ? tw : th;        // of the image itself
    begin_plain(cb, to, W, H, VK_ATTACHMENT_LOAD_OP_CLEAR);
    if (shown.tex && shown.w > 0 && shown.h > 0) {
        Tex& t = tex_of(shown.tex);
        static std::unordered_map<int, VkPipeline> made;
        VkPipeline& p = made[(int)f];
        if (!p) {
            VkPipelineColorBlendAttachmentState ba{};
            ba.colorWriteMask = 15;
            p = pipe_make(shader_module(SHOW_VS, false).m, shader_module(SHOW_FS, true).m, copy_pl, NO_VERTICES, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, ba, -1, false, f);
        }
        const float sx = shown.ww > 0 ? (float)tw / (float)shown.ww : 1, sy = shown.wh > 0 ? (float)th / (float)shown.wh : 1;
        const float x = (float)shown.x * sx, y = (float)shown.y * sy, w = (float)shown.w * sx, h = (float)shown.h * sy;
        VkViewport v{x, y, w, h, 0, 1};
        float uv[8] = {1, 0, 0, 0, 0, 1, 0, 0};          // u, v = these by (a, b, 1): how far across and down the rectangle in the image
        if (flip) { v.y = (float)H - y - h; const float m[8] = {1, 0, 0, 0, 0, -1, 1, 0}; std::memcpy(uv, m, sizeof uv); }
        else if (turn == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR) { v = {(float)W - y - h, x, h, w, 0, 1}; const float m[8] = {0, 1, 0, 0, -1, 0, 1, 0}; std::memcpy(uv, m, sizeof uv); }
        else if (turn == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR) { v = {y, (float)H - x - w, h, w, 0, 1}; const float m[8] = {0, -1, 1, 0, 1, 0, 0, 0}; std::memcpy(uv, m, sizeof uv); }
        else if (turn == VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR) { v.x = (float)W - x - w; v.y = (float)H - y - h; const float m[8] = {-1, 0, 1, 0, 0, -1, 1, 0}; std::memcpy(uv, m, sizeof uv); }
        SetKey k;
        k.k[0] = (uint64_t)t.img.v; k.k[2] = (uint64_t)dummy.v;
        k.k[1] = k.k[3] = (uint64_t)sampler(SMOOTH, 0);
        const VkDescriptorSet set = images_set(*streams[cur].s, k, 2);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, copy_pl, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(cb, copy_pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof uv, uv);
        plain_draw(cb, p, v, {{0, 0}, {(uint32_t)W, (uint32_t)H}});
    }
    vkCmdEndRendering(cb);
}

// ---- gl.h's functions -----------------------------------------------------------------------------------------------
bool cut_on = false, mask[4] = {true, true, true, true}, mask_depth = true;
Area cut_at;
VkClearColorValue clear_color{{0, 0, 0, 1}};
float clear_depth = 1;
GLuint fb_draw = 0, fb_read = 0, pack = 0;
std::vector<Buf> gl_bufs(1);
bool small_ok = false;
bool has_bc = false;                                     // the chip reads BC1 textures

void out_of_scope(const char* what) { die(what); }
template <class T> struct None;
template <class R, class... A> struct None<R(APIENTRY*)(A...)> {
    static R APIENTRY f(A...) { out_of_scope("a function of OpenGL that the Vulkan renderer has not"); if constexpr (!std::is_void_v<R>) return R{}; }
};

GLenum APIENTRY f_GetError() { return 0; }
const GLubyte* APIENTRY f_GetString(GLenum) { return (const GLubyte*)chip_name.c_str(); }
void APIENTRY f_Enable(GLenum c) { if (c == GL_SCISSOR_TEST) cut_on = true; }
void APIENTRY f_Disable(GLenum c) { if (c == GL_SCISSOR_TEST) cut_on = false; }
GLboolean APIENTRY f_IsEnabled(GLenum c) { return c == GL_SCISSOR_TEST && cut_on; }
void APIENTRY f_GetIntegerv(GLenum n, GLint* v) { *v = n == GL_READ_FRAMEBUFFER_BINDING ? (GLint)fb_read : 0; }
void APIENTRY f_Scissor(GLint x, GLint y, GLsizei w, GLsizei h) { cut_at = {x, y, x + w, y + h}; }
void APIENTRY f_ClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a) { clear_color = {{r, g, b, a}}; }
void APIENTRY f_ClearDepth(GLdouble d) { clear_depth = (float)d; }
void APIENTRY f_ColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a) { mask[0] = r; mask[1] = g; mask[2] = b; mask[3] = a; }
void APIENTRY f_DepthMask(GLboolean d) { mask_depth = d; }
void APIENTRY f_PixelStorei(GLenum, GLint) {}
void APIENTRY f_TextureParameteri(GLuint, GLenum, GLint) {}

void APIENTRY f_Clear(GLbitfield what) {
    if (!fb_draw) return;                                // the screen begins black
    Fbo& f = fbos[fb_draw];
    Tex& t = tex_of(f.col);
    Area a{0, 0, t.w, t.h};
    if (cut_on) { a.x0 = std::clamp(cut_at.x0, 0, t.w); a.y0 = std::clamp(cut_at.y0, 0, t.h); a.x1 = std::clamp(cut_at.x1, 0, t.w); a.y1 = std::clamp(cut_at.y1, 0, t.h); }
    const bool dep = (what & GL_DEPTH_BUFFER_BIT) && mask_depth && f.dep;
    const bool some = (what & GL_COLOR_BUFFER_BIT) && (mask[0] || mask[1] || mask[2] || mask[3]), whole = some && mask[0] && mask[1] && mask[2] && mask[3];
    if (!a.some() || (!some && !dep)) return;
    begin(MAIN);
    if (pass_fbo == fb_draw) pass_end();
    Clear& c = f.clear;
    if ((c.col || c.dep) && !(c.at == a)) { pass_begin(fb_draw, true); pass_end(); }        // another clear waits
    c.at = a;
    if (dep) { c.dep = true; c.depth = clear_depth; }
    if (whole) { c.col = true; c.color = clear_color; }
    if (!some || whole) return;
    pass_begin(fb_draw, false);                          // only some of its channels: drawn
    static std::unordered_map<int, VkPipeline> made;
    const int k = mask[0] | mask[1] << 1 | mask[2] << 2 | mask[3] << 3 | pass_depth << 4;
    VkPipeline& at = made[k];
    if (!at) {
        VkPipelineColorBlendAttachmentState ba{};
        ba.colorWriteMask = (VkColorComponentFlags)(k & 15);
        at = pipe_make(shader_module(COPY_VS, false).m, shader_module(CLEAR_FS, true).m, copy_pl, NO_VERTICES, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, ba, -1, pass_depth);
    }
    const VkPipeline p = at;
    VkCommandBuffer cb = streams[MAIN].s->cb;
    pen([cb, p, a, w = t.w, h = t.h, color = clear_color] {
        vkCmdPushConstants(cb, copy_pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16, &color);
        plain_draw(cb, p, {0, 0, (float)w, (float)h, 0, 1}, {{a.x0, a.y0}, {(uint32_t)(a.x1 - a.x0), (uint32_t)(a.y1 - a.y0)}});
        unbind();
    });
}

void APIENTRY f_CreateTextures(GLenum, GLsizei n, GLuint* out) {
    for (GLsizei i = 0; i < n; ++i) {
        if (tex_free.empty()) { tex_free.push_back((GLuint)texs.size()); texs.emplace_back(); }
        out[i] = tex_free.back();
        tex_free.pop_back();
        texs[out[i]] = Tex{};
        texs[out[i]].used = true;
    }
}
void APIENTRY f_TextureStorage2D(GLuint name, GLsizei levels, GLenum format, GLsizei w, GLsizei h) {
    Tex& t = tex_of(name);
    t.w = w; t.h = h; t.levels = levels;
    t.f = format == GL_DEPTH_COMPONENT32F ? DEPTH : format == GL_RGB565 && small_ok ? SMALL : !has_bc ? RGBA : format == VKGL_BC1 ? BC1 :
          format == VKGL_BC1A ? BC1A : format == VKGL_BC2 ? BC2 : format == VKGL_BC3 ? BC3 : format == VKGL_BC7 ? BC7 : RGBA;
}
void APIENTRY f_DeleteTextures(GLsizei n, const GLuint* names) {
    for (GLsizei i = 0; i < n; ++i) {
        if (!names[i]) continue;
        Tex& t = tex_of(names[i]);
        for (Fbo& f : fbos) if (f.used && (f.col == names[i] || f.dep == names[i])) { if (pass_fbo && &fbos[pass_fbo] == &f) pass_end(); f.clear = Clear{}; }
        if (shown.tex == names[i]) shown.tex = 0;
        drop_later(t.img);
        t = Tex{};
        tex_free.push_back(names[i]);
    }
}
// a whole level of a texture; its pixels: px, or in that buffer
void level_up(GLuint name, int level, int w, int h, const void* px, VkBuffer from, size_t at) {
    Tex& t = tex_of(name);
    Slot& s = begin(MAIN);
    const uint64_t serial = streams[MAIN].serial;
    // read or drawn by this submission's commands, or this level sent in it already: the uploads all come before those, so a new image
    if (t.img.i && (t.img.touched[MAIN] == serial || (t.img.up_serial == serial && t.img.up_levels >> level & 1))) drop_later(t.img);
    const bool timed = g_vperf_on;
    const auto t0 = timed ? Clock::now() : Clock::time_point{};
    Img& im = ready(t, USE_TEXTURE);
    if (timed) sent_up.images += ms_since(t0);
    const auto t1 = timed ? Clock::now() : t0;
    const size_t unit = t.f == BC1 || t.f == BC1A ? 8 : t.f == BC2 || t.f == BC3 || t.f == BC7 ? 16 : 0;
    const size_t n = unit ? (size_t)((w + 3) / 4) * (size_t)((h + 3) / 4) * unit : (size_t)w * (size_t)h * 4;
    if (px) {
        Buf& b = s.data.room(n, 16, at);
        std::memcpy(b.p + at, px, n);
        from = b.b;
    }
    if (timed) sent_up.copy += ms_since(t1), sent_up.bytes += n;
    if (im.up_serial != serial) {
        ups_before.push_back(barrier(im, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, false));
        ups_after.push_back(to_read(im));
        im.up_serial = serial;
        im.up_levels = 0;
        im.up_at = ups.size();
        ups.push_back({im.i, from, {}});
    } else if (ups[im.up_at].from != from) {             // on in the next buffer
        im.up_at = ups.size();
        ups.push_back({im.i, from, {}});
    }
    im.up_levels |= 1u << level;
    ups[im.up_at].parts.push_back({at, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, (uint32_t)level, 0, 1}, {0, 0, 0}, {(uint32_t)w, (uint32_t)h, 1}});
    t.efb = false;
}

void APIENTRY f_TextureSubImage2D(GLuint name, GLint level, GLint, GLint, GLsizei w, GLsizei h, GLenum, GLenum, const void* px) { level_up(name, level, w, h, px, VK_NULL_HANDLE, 0); }

void APIENTRY f_CreateFramebuffers(GLsizei n, GLuint* out) {
    for (GLsizei i = 0; i < n; ++i) {
        if (fbo_free.empty()) { fbo_free.push_back((GLuint)fbos.size()); fbos.emplace_back(); }
        out[i] = fbo_free.back();
        fbo_free.pop_back();
        fbos[out[i]] = Fbo{};
        fbos[out[i]].used = true;
    }
}
void APIENTRY f_DeleteFramebuffers(GLsizei n, const GLuint* names) {
    for (GLsizei i = 0; i < n; ++i) {
        if (!names[i]) continue;
        if (pass_fbo == names[i]) pass_end();
        fbos[names[i]] = Fbo{};
        fbo_free.push_back(names[i]);
    }
}
void APIENTRY f_NamedFramebufferTexture(GLuint fb, GLenum where, GLuint tex, GLint) {
    Fbo& f = fbos[fb];
    if (f.clear.col || f.clear.dep) pass_begin(fb, true);
    if (pass_fbo == fb) pass_end();
    (where == GL_DEPTH_ATTACHMENT ? f.dep : f.col) = tex;
}
void APIENTRY f_BindFramebuffer(GLenum where, GLuint fb) {
    if (where != GL_READ_FRAMEBUFFER) fb_draw = fb;
    if (where != GL_DRAW_FRAMEBUFFER) fb_read = fb;
}
GLenum APIENTRY f_CheckNamedFramebufferStatus(GLuint, GLenum) { return GL_FRAMEBUFFER_COMPLETE; }

void blit(GLuint from, GLuint to, bool target, VkOffset3D a0, VkOffset3D a1, VkOffset3D b0, VkOffset3D b1, VkFilter how) {
    if (!from || !to) return;
    Tex &f = tex_of(from), &t = tex_of(to);
    const bool depth = f.f == DEPTH;
    if (!f.img.i) return;                                // nothing was ever drawn there
    settle(from);
    settle(to);
    touch(f.img);
    ready(t, target ? depth ? USE_DEPTH : USE_TARGET : USE_TEXTURE);
    touch(t.img);
    VkCommandBuffer cb = streams[cur].s->cb;
    const bool same = f.f == t.f && a1.x - a0.x == b1.x - b0.x && a1.y - a0.y == b1.y - b0.y && b1.x > b0.x && b1.y > b0.y;
    if (same) {                                          // cut to what both have
        const int l = std::max({0, -a0.x, -b0.x}), u = std::max({0, -a0.y, -b0.y}), r = std::max({0, a1.x - f.w, b1.x - t.w}), d = std::max({0, a1.y - f.h, b1.y - t.h});
        a0.x += l; b0.x += l; a0.y += u; b0.y += u; a1.x -= r; b1.x -= r; a1.y -= d; b1.y -= d;
        if (a1.x <= a0.x || a1.y <= a0.y) return;
    } else {
        if (depth && !depth_blits) return;
        a1.x = std::min(a1.x, f.w); a1.y = std::min(a1.y, f.h);
    }
    const bool all = std::min(b0.x, b1.x) == 0 && std::min(b0.y, b1.y) == 0 && std::max(b0.x, b1.x) == t.w && std::max(b0.y, b1.y) == t.h;
    VkImageMemoryBarrier2 b[2] = {barrier(f.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, MOVE, VK_ACCESS_2_TRANSFER_READ_BIT),
                                  barrier(t.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, MOVE, VK_ACCESS_2_TRANSFER_WRITE_BIT, !all)};
    on(cb, [cb, both = std::to_array(b)] { barriers(cb, both.data(), 2); });
    const VkImageSubresourceLayers l{(VkImageAspectFlags)(depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), 0, 0, 1};
    if (same) {
        VkImageCopy c{l, a0, l, b0, {(uint32_t)(a1.x - a0.x), (uint32_t)(a1.y - a0.y), 1}};
        on(cb, [cb, c, x = f.img.i, y = t.img.i] { vkCmdCopyImage(cb, x, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, y, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c); });
    } else {
        VkImageBlit c{l, {a0, a1}, l, {b0, b1}};
        on(cb, [cb, c, how, x = f.img.i, y = t.img.i] { vkCmdBlitImage(cb, x, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, y, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c, how); });
    }
    settled(cb, f);
    settled(cb, t);
}
void APIENTRY f_BlitNamedFramebuffer(GLuint from, GLuint to, GLint ax0, GLint ay0, GLint ax1, GLint ay1, GLint bx0, GLint by0, GLint bx1, GLint by1, GLbitfield what, GLenum how) {
    const Fbo &f = fbos[from], &t = fbos[to];
    if (what & GL_COLOR_BUFFER_BIT)
        blit(f.col, t.col, t.dep != 0, {ax0, ay0, 0}, {ax1, ay1, 1}, {bx0, by0, 0}, {bx1, by1, 1}, how == GL_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
    if (what & GL_DEPTH_BUFFER_BIT) blit(f.dep, t.dep, true, {ax0, ay0, 0}, {ax1, ay1, 1}, {bx0, by0, 0}, {bx1, by1, 1}, VK_FILTER_NEAREST);
}

// ---- reading back
Buf back;
void image_out(VkCommandBuffer cb, Img& t, int level, int x, int y, int w, int h, VkBuffer to) {
    VkImageMemoryBarrier2 b = barrier(t, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, MOVE, VK_ACCESS_2_TRANSFER_READ_BIT);
    VkBufferImageCopy c{0, 0, 0, {(VkImageAspectFlags)(t.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), (uint32_t)level, 0, 1}, {x, y, 0}, {(uint32_t)w, (uint32_t)h, 1}};
    on(cb, [cb, b, c, to, i = t.i] {
        barriers(cb, &b, 1);
        vkCmdCopyImageToBuffer(cb, i, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to, 1, &c);
        VkMemoryBarrier2 m{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, nullptr, MOVE, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT};
        VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        d.memoryBarrierCount = 1;
        d.pMemoryBarriers = &m;
        vkCmdPipelineBarrier2(cb, &d);
    });
}
uint8_t* read_wait(size_t n, const std::function<void(VkBuffer)>& record) {
    if (back.size < n) { pen_wait(); hand_rest(); vkDeviceWaitIdle(dev); buf_drop(back); back = buf_make(n, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true); }
    record(back.b);
    const uint64_t mine = streams[cur].serial;
    send(cur, cur == SIDE ? 2 : 0);
    wait_for(cur, mine);
    return back.p;
}
void image_read(GLuint name, int level, int x, int y, int w, int h, void* px) {
    Tex& t = tex_of(name);
    const size_t n = (size_t)w * (size_t)h;
    if (!t.img.i) { std::memset(px, 0, n * 4); return; }
    settle(name);
    const uint8_t* p = read_wait(n * 4, [&](VkBuffer b) {
        touch(t.img);
        VkCommandBuffer cb = streams[cur].s->cb;
        image_out(cb, t.img, level, x, y, w, h, b);
        settled(cb, t);
    });
    if (t.f != SMALL) { std::memcpy(px, p, n * 4); return; }
    auto* o = static_cast<uint8_t*>(px);
    for (size_t i = 0; i < n; ++i, o += 4) {
        uint16_t v;
        std::memcpy(&v, p + 2 * i, 2);
        const int r = v >> 11, g = v >> 5 & 63, bl = v & 31;
        o[0] = (uint8_t)(r << 3 | r >> 2); o[1] = (uint8_t)(g << 2 | g >> 4); o[2] = (uint8_t)(bl << 3 | bl >> 2); o[3] = 255;
    }
}
void APIENTRY f_GetTextureImage(GLuint name, GLint level, GLenum, GLenum, GLsizei, void* px) {
    const Tex& t = tex_of(name);
    image_read(name, level, 0, 0, std::max(1, t.w >> level), std::max(1, t.h >> level), px);
}
void APIENTRY f_ReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum what, GLenum, void* px) {
    if (fb_read) {
        const GLuint name = what == GL_DEPTH_COMPONENT ? fbos[fb_read].dep : fbos[fb_read].col;
        if (!pack) { image_read(name, 0, x, y, w, h, px); return; }
        Tex& t = tex_of(name);
        settle(name);
        touch(t.img);
        VkCommandBuffer cb = streams[cur].s->cb;
        image_out(cb, t.img, 0, x, y, w, h, gl_bufs[pack].b);
        settled(cb, t);
        return;
    }
    // the screen: drawn once more into an image that can be read
    auto draw = [&](VkBuffer to) {
        begin(cur);
        if (shown.tex) touch(tex_of(shown.tex).img);
        if (shot.i && (shot.w != w || shot.h != h)) drop_later(shot);
        if (!shot.i) shot = img_make(w, h, 1, RGBA, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        touch(shot);
        VkCommandBuffer cb = streams[cur].s->cb;
        if (cur == MAIN) { pass_end(); pen([] { unbind(); }); pen_wait(); }        // show() writes there itself, this once
        auto b = barrier(shot, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, false);
        barriers(cb, &b, 1);
        show(cb, shot.v, RGBA, w, h, VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR, true);
        image_out(cb, shot, 0, 0, 0, w, h, to);
    };
    if (pack) { draw(gl_bufs[pack].b); return; }
    std::memcpy(px, read_wait((size_t)w * (size_t)h * 4, draw), (size_t)w * (size_t)h * 4);
}
void APIENTRY f_CreateBuffers(GLsizei n, GLuint* out) { for (GLsizei i = 0; i < n; ++i) { out[i] = (GLuint)gl_bufs.size(); gl_bufs.emplace_back(); } }
void APIENTRY f_NamedBufferStorage(GLuint b, GLsizeiptr n, const void*, GLbitfield) { gl_bufs[b] = buf_make((size_t)n, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true); }
void* APIENTRY f_MapNamedBufferRange(GLuint b, GLintptr at, GLsizeiptr, GLbitfield) { return gl_bufs[b].p + at; }
void APIENTRY f_BindBuffer(GLenum, GLuint b) { pack = b; }
void APIENTRY f_Finish() { if (streams[SIDE].open) send(SIDE, 2); if (streams[MAIN].open) send(MAIN, 0); pen_wait(); hand_rest(); vkDeviceWaitIdle(dev); }

// ---- the pieces of a draw, joined into one call by an index list that starts a new strip at 0xFFFF; the lists
// depend on the pieces' lengths alone, come back every frame, and are written once (gles.cpp) ------------------------
struct Joined { std::vector<uint32_t> n; uint32_t at, count; };
struct Joins {
    static constexpr uint32_t MAX = 4u << 20;
    std::unordered_multimap<uint64_t, Joined> known;
    Buf buf;
    uint32_t used = 0;
    const Joined& get(const uint32_t* n, size_t pieces, uint32_t total) {
        uint64_t h = 1469598103934665603ull;
        for (size_t i = 0; i < pieces; ++i) h = (h ^ n[i]) * 1099511628211ull;
        for (auto [a, b] = known.equal_range(h); a != b; ++a) if (a->second.n.size() == pieces && !std::memcmp(a->second.n.data(), n, pieces * 4)) return a->second;
        const uint32_t count = total + (uint32_t)pieces - 1;
        if (buf.b && used + count > MAX) {               // full: a new one, this one goes when the chip is done with it
            streams[MAIN].s->old.push_back(buf);
            buf = Buf{};
            known.clear();
            used = 0;
        }
        if (!buf.b) buf = buf_make((size_t)MAX * 2, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
        auto* p = reinterpret_cast<uint16_t*>(buf.p) + used;
        uint32_t v = 0;
        for (size_t i = 0; i < pieces; ++i) {
            if (i) *p++ = 0xFFFF;
            for (uint32_t j = 0; j < n[i]; ++j) *p++ = (uint16_t)v++;
        }
        auto it = known.emplace(h, Joined{std::vector<uint32_t>(n, n + pieces), used, count});
        used = (used + count + 1) & ~1u;
        return it->second;
    }
} joins;

VkDescriptorSetLayout set_layout(VkDescriptorType type, uint32_t n, bool vertex_first) {
    VkDescriptorSetLayoutBinding b[8];
    for (uint32_t i = 0; i < n; ++i) b[i] = {i, type, 1, (VkShaderStageFlags)(vertex_first && !i ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT), nullptr};
    VkDescriptorSetLayoutCreateInfo c{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    c.bindingCount = n;
    c.pBindings = b;
    VkDescriptorSetLayout l;
    VK(vkCreateDescriptorSetLayout(dev, &c, nullptr, &l));
    return l;
}

// ---- a driver of the player's own (WIIKIT_DRIVER: its file; WIIKIT_DRIVER_HOOKS: where the port's helper libraries are) -----------
std::string driver_fault;
bool driver_on = false;                              // it is the one being opened, or in use
std::string driver_tag;                              // its size: two of them may call themselves the same (the cache's file)
#ifdef __ANDROID__
bool (*driver_taken)() = nullptr;
void driver_find() {
    const char *file = std::getenv("WIIKIT_DRIVER"), *hooks = std::getenv("WIIKIT_DRIVER_HOOKS");
    if (!file || !*file || !hooks || driver_on || !driver_fault.empty()) return;
    const std::string all = file;
    const size_t at = all.rfind('/') + 1;
    void* lib = dlopen("libdriver.so", RTLD_NOW | RTLD_LOCAL);      // (stays, as the driver does)
    auto open = lib ? reinterpret_cast<const char* (*)(const char*, const char*, const char*)>(dlsym(lib, "driver_open")) : nullptr;
    driver_taken = lib ? reinterpret_cast<bool (*)()>(dlsym(lib, "driver_taken")) : nullptr;
    const char* wrong = open && driver_taken ? open(hooks, all.substr(0, at).c_str(), all.c_str() + at) : dlerror();
    if (!open || !driver_taken || wrong) { driver_fault = wrong ? wrong : "?"; return; }
    std::error_code ec;
    driver_tag = " " + std::to_string(std::filesystem::file_size(all, ec));
    driver_on = true;
}
#endif

void open_device(bool debug) {
    family = 0;
    if (!SDL_Vulkan_LoadLibrary(driver_on ? "libdriver.so" : nullptr)) die(SDL_GetError());
    get_proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_Vulkan_GetVkGetInstanceProcAddr());
    if (!get_proc) die("no way into Vulkan");
    auto version = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(get_proc(nullptr, "vkEnumerateInstanceVersion"));
    uint32_t has = VK_API_VERSION_1_0;
    if (version) version(&has);
    if (has < VK_API_VERSION_1_3) die("this system's Vulkan is older than 1.3");
    auto create = reinterpret_cast<PFN_vkCreateInstance>(get_proc(nullptr, "vkCreateInstance"));
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "wiikit", 1, "wiikit", 1, VK_API_VERSION_1_3};
    VkInstanceCreateInfo ic{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ic.pApplicationInfo = &app;
    const char* layer = "VK_LAYER_KHRONOS_validation";
    Uint32 ns = 0;
    const char* const* need = SDL_Vulkan_GetInstanceExtensions(&ns);
    if (!need) die("no surface for a window");
    std::vector<const char*> exts(need, need + ns);
    const VkBool32 yes = VK_TRUE;
    VkLayerSettingEXT set{layer, "validate_sync", VK_LAYER_SETTING_TYPE_BOOL32_EXT, 1, &yes};
    VkLayerSettingsCreateInfoEXT sets{VK_STRUCTURE_TYPE_LAYER_SETTINGS_CREATE_INFO_EXT, nullptr, 1, &set};
    if (debug) {
        exts.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        exts.push_back(VK_EXT_LAYER_SETTINGS_EXTENSION_NAME);
        ic.enabledLayerCount = 1; ic.ppEnabledLayerNames = &layer;
        ic.pNext = &sets;
    }
    ic.enabledExtensionCount = (uint32_t)exts.size(); ic.ppEnabledExtensionNames = exts.data();
    VkResult made = create(&ic, nullptr, &inst);
    if (debug && (made == VK_ERROR_LAYER_NOT_PRESENT || made == VK_ERROR_EXTENSION_NOT_PRESENT)) {        // no validation layer here: then without
        say("no validation layer: its checks are not made");
        debug = false;
        ic.enabledLayerCount = 0; ic.enabledExtensionCount = ns; ic.pNext = nullptr;
        made = create(&ic, nullptr, &inst);
    }
    if (made != VK_SUCCESS) die("no Vulkan instance", made);
#ifdef __ANDROID__
    if (driver_on && !driver_taken()) die("the file could not be loaded as a driver");
#endif
#define LOAD(n) n = reinterpret_cast<PFN_##n>(get_proc(inst, #n)); if (!n) die("no " #n);
    I_FUNCS(LOAD)
#undef LOAD
    if (debug) {
        VkDebugUtilsMessengerCreateInfoEXT m{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
        m.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
        m.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
        m.pfnUserCallback = on_message;
        VkDebugUtilsMessengerEXT h;
        VK(reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(get_proc(inst, "vkCreateDebugUtilsMessengerEXT"))(inst, &m, nullptr, &h));
    }
    uint32_t n = 16;
    VkPhysicalDevice all[16];
    if (VkResult r = vkEnumeratePhysicalDevices(inst, &n, all); r != VK_SUCCESS && r != VK_INCOMPLETE) die("no graphics chip", r);
    int best = -1;
    VkPhysicalDeviceVulkan12Properties p12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
    VkPhysicalDeviceVulkan11Properties p11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES, &p12};
    VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &p11}, mine{};
    static const char* want_name = std::getenv("WIIKIT_VKDEVICE");
    for (uint32_t i = 0; i < n; ++i) {
        vkGetPhysicalDeviceProperties2(all[i], &props);
        const auto& p = props.properties;
        if (p.apiVersion < VK_API_VERSION_1_3 || (want_name && !std::strstr(p.deviceName, want_name))) continue;
        const int rank = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : 1;
        if (rank <= best) continue;
        best = rank;
        phys = all[i];
        mine = props;
        chip_name = std::string(p.deviceName) + ", Vulkan " + std::to_string(VK_API_VERSION_MAJOR(p.apiVersion)) + "." + std::to_string(VK_API_VERSION_MINOR(p.apiVersion)) + "." +
                    std::to_string(VK_API_VERSION_PATCH(p.apiVersion)) + ", " + p12.driverName + " " + p12.driverInfo;
    }
    if (best < 0) die("no graphics chip with Vulkan 1.3");
    limits = mine.properties.limits;
    dark_writes = mine.properties.vendorID == 0x5143;      // Qualcomm
    if (const char* e = std::getenv("WIIKIT_VKDARK")) { dark_writes = e[0] == '1'; say("WIIKIT_VKDARK %d, a test", dark_writes); }
    unified = mine.properties.deviceType != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    tick_ns = limits.timestampPeriod;
    uni_align = std::max<size_t>(16, limits.minUniformBufferOffsetAlignment);
    vkGetPhysicalDeviceMemoryProperties(phys, &mem_props);

    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
    VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f12};
    vkGetPhysicalDeviceFeatures2(phys, &f);
    if (!f13.dynamicRendering || !f13.synchronization2 || !f12.timelineSemaphore) die("a part of Vulkan 1.3 is missing");
    has_dual = f.features.dualSrcBlend && !gles_left_out("dual_source");
    has_logic = f.features.logicOp;
    VkPhysicalDeviceVulkan13Features w13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    w13.dynamicRendering = w13.synchronization2 = VK_TRUE;
    VkPhysicalDeviceVulkan12Features w12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &w13};
    w12.timelineSemaphore = VK_TRUE;
    VkPhysicalDeviceFeatures2 want{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &w12};
    want.features.dualSrcBlend = has_dual;
    want.features.logicOp = has_logic;
    want.features.textureCompressionBC = has_bc = f.features.textureCompressionBC;
    say("compressed textures the chip reads: BC %s, ETC2 %s, ASTC %s", f.features.textureCompressionBC ? "yes" : "no", f.features.textureCompressionETC2 ? "yes" : "no", f.features.textureCompressionASTC_LDR ? "yes" : "no");
    want.features.pipelineStatisticsQuery = parts_count = (parts_on & 2) && f.features.pipelineStatisticsQuery;
    uint32_t nq = 8;
    VkQueueFamilyProperties qf[8];
    vkGetPhysicalDeviceQueueFamilyProperties(phys, &nq, qf);
    while (family < nq && !(qf[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++family;
    if (family == nq) die("no queue that draws");
    const float prio[2] = {1, 1};
    const uint32_t queues = std::min(qf[family].queueCount, 2u);
    VkDeviceQueueCreateInfo qc{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, family, queues, prio};
    VkDeviceCreateInfo dc{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &want};
    const char* wanted[2] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_EXT_LOAD_STORE_OP_NONE_EXTENSION_NAME};
    uint32_t nx = 0;
    vkEnumerateDeviceExtensionProperties(phys, nullptr, &nx, nullptr);
    std::vector<VkExtensionProperties> xs(nx);
    vkEnumerateDeviceExtensionProperties(phys, nullptr, &nx, xs.data());
    for (const auto& x : xs) load_none |= !std::strcmp(x.extensionName, wanted[1]);
    dc.enabledExtensionCount = load_none ? 2 : 1; dc.ppEnabledExtensionNames = wanted;
    dc.queueCreateInfoCount = 1;
    dc.pQueueCreateInfos = &qc;
    VK(vkCreateDevice(phys, &dc, nullptr, &dev));
#define LOAD(n) n = reinterpret_cast<PFN_##n>(vkGetDeviceProcAddr(dev, #n)); if (!n) die("no " #n);
    D_FUNCS(LOAD)
#undef LOAD
    vkGetDeviceQueue(dev, family, 0, &queue);
    if (queues > 1) vkGetDeviceQueue(dev, family, 1, &queue_hand);
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(phys, DEPTH, &fp);
    depth_blits = (fp.optimalTilingFeatures & (VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT)) == (VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT);
    vkGetPhysicalDeviceFormatProperties(phys, SMALL, &fp);
    constexpr VkFormatFeatureFlags use = VK_FORMAT_FEATURE_BLIT_DST_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    small_ok = (fp.optimalTilingFeatures & use) == use;

    uni_layout = set_layout(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 2, true);
    tex_layout = set_layout(VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8, false);
    mat_layout = set_layout(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, true);
    copy_layout = set_layout(VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2, false);
    const VkDescriptorSetLayout draw_sets[3] = {uni_layout, tex_layout, mat_layout};
    VkPipelineLayoutCreateInfo lc{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    lc.setLayoutCount = 3;
    lc.pSetLayouts = draw_sets;
    if (const char* e = std::getenv("WIIKIT_VKGENERAL")) general_way = std::atoi(e);
    if (limits.maxPushConstantsSize < PACKED_BYTES) general_way = 0;
    if (general_way != 1) say("the general effect: %s (the chip takes %u bytes of constants)", general_way ? "always, a test" : "never", limits.maxPushConstantsSize);
    const VkPushConstantRange packed{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, PACKED_BYTES};
    lc.pushConstantRangeCount = general_way ? 1 : 0;
    lc.pPushConstantRanges = &packed;
    VK(vkCreatePipelineLayout(dev, &lc, nullptr, &draw_pl));
    VkPushConstantRange range{VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32};
    lc.setLayoutCount = 1;
    lc.pSetLayouts = &copy_layout;
    lc.pushConstantRangeCount = 1;
    lc.pPushConstantRanges = &range;
    VK(vkCreatePipelineLayout(dev, &lc, nullptr, &copy_pl));
    fixed_pool = sets_pool(512, 64, 768);

    for (Stream& t : streams) {
        for (Slot& s : t.slots) {
            VkCommandPoolCreateInfo c{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, 0, family};
            VK(vkCreateCommandPool(dev, &c, nullptr, &s.pool));
            VkCommandBufferAllocateInfo a{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, s.pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 2};
            VkCommandBuffer cb[2];
            VK(vkAllocateCommandBuffers(dev, &a, cb));
            s.up = cb[0]; s.cb = cb[1];
            VkQueryPoolCreateInfo q{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            q.queryType = VK_QUERY_TYPE_TIMESTAMP;
            q.queryCount = 2;
            VK(vkCreateQueryPool(dev, &q, nullptr, &s.q));
            q.queryCount = PARTS;
            if (parts_on & 1) VK(vkCreateQueryPool(dev, &q, nullptr, &s.parts_q));
            q.queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS;
            q.queryCount = 1;
            q.pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_VERTICES_BIT | VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_PRIMITIVES_BIT | VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT |
                                   VK_QUERY_PIPELINE_STATISTIC_CLIPPING_INVOCATIONS_BIT | VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT | VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT;
            if (parts_count) VK(vkCreateQueryPool(dev, &q, nullptr, &s.count_q));
        }
        VkSemaphoreTypeCreateInfo kind{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, nullptr, VK_SEMAPHORE_TYPE_TIMELINE, 0};
        VkSemaphoreCreateInfo sc{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &kind};
        VK(vkCreateSemaphore(dev, &sc, nullptr, &t.line));
    }
    for (VkSemaphore& g : got) { VkSemaphoreCreateInfo sc{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO}; VK(vkCreateSemaphore(dev, &sc, nullptr, &g)); }
    VkPipelineCacheCreateInfo pc{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    VK(vkCreatePipelineCache(dev, &pc, nullptr, &pipe_cache));
    quad_ix = buf_make(65536 / 4 * 6 * 2, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    auto* ix = reinterpret_cast<uint16_t*>(quad_ix.p);
    for (uint32_t k = 0; k < 65536 / 4; ++k) for (uint32_t d : {0u, 1u, 2u, 0u, 2u, 3u}) *ix++ = (uint16_t)(4 * k + d);
    zeros = buf_make(64, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    std::memset(zeros.p, 0, 64);
    GLuint black = 0;
    f_CreateTextures(GL_TEXTURE_2D, 1, &black);
    f_TextureStorage2D(black, 1, GL_RGBA8, 1, 1);
    const uint8_t px[4] = {0, 0, 0, 255};
    f_TextureSubImage2D(black, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    dummy = texs[black].img;                             // (never deleted)
    say("%s: second blend colour %s, logic operations %s, depth blits %s, small pictures %s", chip_name.c_str(), has_dual ? "yes" : "no", has_logic ? "yes" : "no",
        depth_blits ? "yes" : "no", small_ok ? "yes" : "no");
}

}  // namespace

// ---- vkgl.h --------------------------------------------------------------------------------------------------------------
bool vkgl_open(bool debug, std::string& why) {
    static bool opened = false;
    if (opened) return true;                             // tried again for the window's sake: all this stands
    opening = true;
#ifdef __ANDROID__
    driver_find();
#endif
    for (;;) {
        try { open_device(debug); break; } catch (const Fail& f) { why = f.why; }
        if (!driver_on) { opening = false; return false; }
        driver_fault = why;                              // the chosen driver does not do: the device's own
        driver_on = false;
        SDL_Vulkan_UnloadLibrary();
    }
    if (!driver_fault.empty()) say("the chosen driver is not used: %s", driver_fault.c_str());
    opening = false;
    return opened = true;
}
const std::string& vkgl_driver_fault() { return driver_fault; }
bool vkgl_window(SDL_Window* win, std::string& why) {
    window = win;
    if (!surface_make()) { why = std::string("no surface for the window: ") + SDL_GetError(); return false; }
    return true;
}
const char* vkgl_name() { return chip_name.c_str(); }
uint64_t vkgl_faults() { return faults; }

void vkgl_load() {
    pen_on = !(std::getenv("WIIKIT_VKPEN") && std::getenv("WIIKIT_VKPEN")[0] == '0');
    if (pen_on) std::thread(pen_thread).detach();
#define NONE(T, n) n = None<T>::f;
    WIIKIT_GL_FUNCS(NONE)
#undef NONE
    g_gles.dual_source = has_dual;
    glGetError = f_GetError; glGetString = f_GetString; glEnable = f_Enable; glDisable = f_Disable; glIsEnabled = f_IsEnabled;
    glGetIntegerv = f_GetIntegerv; glScissor = f_Scissor; glClear = f_Clear; glClearColor = f_ClearColor; glClearDepth = f_ClearDepth;
    glColorMask = f_ColorMask; glDepthMask = f_DepthMask; glPixelStorei = f_PixelStorei; glTextureParameteri = f_TextureParameteri;
    glCreateTextures = f_CreateTextures; glTextureStorage2D = f_TextureStorage2D; glTextureSubImage2D = f_TextureSubImage2D;
    glDeleteTextures = f_DeleteTextures; glGetTextureImage = f_GetTextureImage; glReadPixels = f_ReadPixels; glFinish = f_Finish;
    glCreateFramebuffers = f_CreateFramebuffers; glDeleteFramebuffers = f_DeleteFramebuffers; glNamedFramebufferTexture = f_NamedFramebufferTexture;
    glBindFramebuffer = f_BindFramebuffer; glCheckNamedFramebufferStatus = f_CheckNamedFramebufferStatus; glBlitNamedFramebuffer = f_BlitNamedFramebuffer;
    glCreateBuffers = f_CreateBuffers; glNamedBufferStorage = f_NamedBufferStorage; glMapNamedBufferRange = f_MapNamedBufferRange; glBindBuffer = f_BindBuffer;
}

void vkgl_warm(const VkglWarm& w, bool (*source)(const std::string&, std::string&, std::string&)) {
    std::vector<std::string> lists = w.lists;
    for (const std::string& p : w.packs) { std::lock_guard<std::mutex> lk(spv_mx); spv_open(p, false); }
    if (!w.folder.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(w.folder, ec);
        { std::lock_guard<std::mutex> lk(spv_mx); spv_open(w.folder + "/shaders.spv", true); }
        pipe_list = w.folder + "/pipelines.txt";
        lists.push_back(pipe_list);
        char name[40];
        std::snprintf(name, sizeof name, "/driver-%016llx.bin", (unsigned long long)text_hash(chip_name + (driver_on ? driver_tag : "")));
        cache_file = w.folder + name;
        std::vector<uint8_t> d;
        if (FILE* f = std::fopen(cache_file.c_str(), "rb")) {
            uint8_t buf[65536];
            for (size_t k; (k = std::fread(buf, 1, sizeof buf, f)) > 0;) d.insert(d.end(), buf, buf + k);
            std::fclose(f);
        }
        VkPipelineCacheCreateInfo pc{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, nullptr, 0, d.size(), d.data()};
        VkPipelineCache c;
        if (!d.empty() && vkCreatePipelineCache(dev, &pc, nullptr, &c) == VK_SUCCESS) { pipe_cache = c; say("the driver's cache: %.1f MB", (double)d.size() / 1048576); }
    }
    lists_done = false;
    std::thread(worker, std::move(lists), source).detach();
}
void vkgl_hold(bool on) { held = on; }
void vkgl_save() { cache_save(); }
int vkgl_made(bool reset) { return reset ? made_waiting.exchange(0) : made_waiting.load(); }
GLuint vkgl_program(const std::string& vs, const std::string& fs, const std::string& line, const uint32_t* packed) {
    std::lock_guard<std::mutex> lk(pipe_mx);
    return program_of(vs, fs, line, packed);
}
void vkgl_general(const std::string& vs, const std::string& fs) {
    std::lock_guard<std::mutex> lk(pipe_mx);
    programs[0].vs = vs;
    programs[0].fs = fs;
}

bool vkgl_passing(GLuint fbo) { return pass_fbo == fbo && streams[MAIN].open; }
void vkgl_expect(const VkglPass& p) { coming = p; }
bool vkgl_uniform_room() {
    Slot& s = begin(MAIN);
    auto room = [](size_t n) { return (n + uni_align - 1) / uni_align * uni_align; };
    if (!s.uni.fits(room(VKGL_MATRIX_WORDS * 4) + room(XF_REST_BYTES) + room(VKGL_PS_BYTES), uni_align)) {      // on to the next buffer, with all
        if (s.uni.cur < s.uni.bufs.size()) { ++s.uni.cur; s.uni.off = 0; }
        uni_fresh = true;
    }
    return std::exchange(uni_fresh, false);
}
uint8_t* vkgl_uniform(int which, size_t bytes) {
    size_t at;
    Buf& b = streams[MAIN].s->uni.room(bytes, uni_align, at);
    (which == 2 ? mat_at : uni_at[which]) = (uint32_t)at;
    if (!b.set) {
        b.set = set_from(fixed_pool, uni_layout);
        b.mats = set_from(fixed_pool, mat_layout);
        VkDescriptorBufferInfo i[3] = {{b.b, 0, XF_REST_BYTES}, {b.b, 0, VKGL_PS_BYTES}, {b.b, 0, VKGL_MATRIX_WORDS * 4}};
        VkWriteDescriptorSet w[3];
        for (uint32_t k = 0; k < 3; ++k) { w[k] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}; w[k].dstSet = k == 2 ? b.mats : b.set; w[k].dstBinding = k % 2; w[k].descriptorCount = 1; w[k].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; w[k].pBufferInfo = &i[k]; }
        vkUpdateDescriptorSets(dev, 3, w, 0, nullptr);
    }
    if (which == 2) mat_set = b.mats;
    else uni_set = b.set;
    return b.p + at;
}
bool vkgl_textures_stale() { begin(MAIN); return tex_stale; }
void vkgl_textures(const GLuint name[8], const uint32_t mode[8][2]) {
    Slot& s = begin(MAIN);
    SetKey k;
    for (int m = 0; m < 8; ++m) {
        Img* t = name[m] && name[m] < texs.size() && texs[name[m]].used && texs[name[m]].img.i ? &texs[name[m]].img : nullptr;
        if (t) t->touched[MAIN] = streams[MAIN].serial;
        k.k[2 * m] = (uint64_t)(t ? t->v : dummy.v);
        k.k[2 * m + 1] = (uint64_t)(t ? sampler(mode[m][0], mode[m][1]) : sampler(0, 0));
    }
    tex_set = images_set(s, k, 8);
    tex_stale = false;
}

namespace {
struct Put {                                             // a draw, as the pen gets it: all its state, and what differs is set
    VkCommandBuffer cb; PipeAt* pipe; VkDescriptorSet uni, tex, mat; uint32_t at[2], mat_at;
    PipeAt* general; const uint32_t* packed;             // what stands in for a pipeline that was not there yet
    VkBuffer vtx, ix;                                    // ix: none without an index list
    VkViewport view; VkRect2D cut;
    int cull, ztest, zwrite, zfunc, topo, restart;
    uint32_t count, from; int32_t base;
    void operator()() {
        VkPipeline p = pipe->second.p.load(std::memory_order_acquire);
        if (general_way == 2) [[unlikely]] {             // a test: really all of them, and it says so
            static uint64_t all = 0, exact = 0;
            if (general) pipe_wait(*general); else ++exact;
            if (++all % 20000 == 0) say("the general effect: %llu draws, %llu of them by their own all the same", (unsigned long long)all, (unsigned long long)exact);
        }
        if (general) [[unlikely]]
            if (VkPipeline q = !p || general_way == 2 ? general->second.p.load(std::memory_order_acquire) : VK_NULL_HANDLE) {
                p = q;
                if (packed != now.packed) { vkCmdPushConstants(cb, draw_pl, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, PACKED_BYTES, packed); now.packed = packed; }
                general_draws.fetch_add(1, std::memory_order_relaxed);
            }
        if (!p) [[unlikely]] p = pipe_wait(*pipe);
        if (p != now.pipe) { vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p); now.pipe = p; if (!tell_once) states_again(); }
        if (parts_on & 16 && now.uni) { uni = now.uni; at[0] = now.at[0]; at[1] = now.at[1]; mat = now.mat; mat_at = now.mat_at; }
        if (mat != now.mat || mat_at != now.mat_at) {
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, draw_pl, 2, 1, &mat, 1, &mat_at);
            now.mat = mat; now.mat_at = mat_at;
        }
        if (uni != now.uni || at[0] != now.at[0] || at[1] != now.at[1] || tex != now.tex) {
            const VkDescriptorSet sets[2] = {uni, tex};
            const bool only_uni = tex == now.tex, only_tex = uni == now.uni && at[0] == now.at[0] && at[1] == now.at[1];
            if (only_tex) vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, draw_pl, 1, 1, &tex, 0, nullptr);
            else vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, draw_pl, 0, only_uni ? 1 : 2, sets, 2, at);
            now.uni = uni; now.at[0] = at[0]; now.at[1] = at[1]; now.tex = tex;
        }
        if (vtx != now.vtx) {
            const VkBuffer b[2] = {vtx, zeros.b};
            const VkDeviceSize o[2] = {0, 0};
            vkCmdBindVertexBuffers(cb, 0, 2, b, o);
            now.vtx = vtx;
        }
        if (std::memcmp(&view, &now.view, sizeof view)) { vkCmdSetViewport(cb, 0, 1, &view); now.view = view; }
        if (std::memcmp(&cut, &now.cut, sizeof cut)) { vkCmdSetScissor(cb, 0, 1, &cut); now.cut = cut; }
        if (cull != now.cull) { vkCmdSetCullMode(cb, (VkCullModeFlags)cull); now.cull = cull; }
        if (ztest != now.ztest) { vkCmdSetDepthTestEnable(cb, (VkBool32)ztest); now.ztest = ztest; }
        if (zwrite != now.zwrite) { vkCmdSetDepthWriteEnable(cb, (VkBool32)zwrite); now.zwrite = zwrite; }
        if (zfunc != now.zfunc) { vkCmdSetDepthCompareOp(cb, (VkCompareOp)zfunc); now.zfunc = zfunc; }
        if (topo != now.topo) { vkCmdSetPrimitiveTopology(cb, (VkPrimitiveTopology)topo); now.topo = topo; }
        if (restart != now.restart) { vkCmdSetPrimitiveRestartEnable(cb, (VkBool32)restart); now.restart = restart; }
        if (ix && ix != now.ix) { vkCmdBindIndexBuffer(cb, ix, 0, VK_INDEX_TYPE_UINT16); now.ix = ix; }
        if (!count) return;
        if (ix) vkCmdDrawIndexed(cb, count, 1, from, base, 0);
        else vkCmdDraw(cb, count, 1, from, 0);
    }
};
}  // namespace
bool idle_tests = false;                                 // vkgl_idle_tests

namespace {
// WIIKIT_VKPASS=32: what differs between a draw and the one before it in its pass
enum { D_PIPE = 1, D_TEX = 2, D_PS = 4, D_REST = 8, D_MAT = 16, D_AREA = 32, D_TEST = 64, D_KIND = 128, D_BUF = 256, D_GAP = 512, D_FIRST = 1024 };
struct Diffs { uint64_t calls = 0, verts = 0, subs = 0; std::map<int, std::pair<uint64_t, uint64_t>> n; } diffs[3];
void diff_count(const Put& q) {
    static Put p{};
    static uint32_t in = 0;
    static uint32_t p_end = 0;
    const uint32_t at = q.ix ? (uint32_t)q.base : q.from;
    int d = 0;
    if (in != passes || p.cb != q.cb) d = D_FIRST;
    else {
        d |= q.pipe != p.pipe ? D_PIPE : 0;
        d |= q.tex != p.tex ? D_TEX : 0;
        d |= q.at[1] != p.at[1] || q.uni != p.uni ? D_PS : 0;
        d |= q.at[0] != p.at[0] || q.uni != p.uni ? D_REST : 0;
        d |= q.mat != p.mat || q.mat_at != p.mat_at ? D_MAT : 0;
        d |= std::memcmp(&q.view, &p.view, sizeof q.view) || std::memcmp(&q.cut, &p.cut, sizeof q.cut) ? D_AREA : 0;
        d |= q.cull != p.cull || q.ztest != p.ztest || (q.ztest && (q.zwrite != p.zwrite || q.zfunc != p.zfunc)) ? D_TEST : 0;
        d |= q.topo != p.topo || q.restart != p.restart || q.ix != p.ix ? D_KIND : 0;
        d |= q.vtx != p.vtx ? D_BUF : 0;
        d |= at != p_end ? D_GAP : 0;
    }
    Diffs& k = diffs[std::clamp(main_kind, 0, 2)];
    ++k.calls; k.verts += q.count;
    auto& e = k.n[d];
    ++e.first; e.second += q.count;
    p = q; in = passes;
    p_end = at + (q.ix ? 0 : q.count);
}
void diff_report() {
    static const char* const names[11] = {"program", "textures", "pixels", "rest", "matrices", "area", "tests", "kind", "buffer", "gap", "FIRST"};
    for (int k = 0; k < 3; ++k) {
        Diffs& s = diffs[k];
        if (!s.calls) continue;
        rt_note("diffs: kind %d: %llu draws, %.1f vertices each", k, (unsigned long long)s.calls, (double)s.verts / (double)s.calls);
        std::vector<std::pair<int, std::pair<uint64_t, uint64_t>>> v(s.n.begin(), s.n.end());
        std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.second.first > b.second.first; });
        for (size_t i = 0; i < v.size() && i < 24; ++i) {
            std::string w;
            for (int b = 0; b < 11; ++b) if (v[i].first >> b & 1) w += std::string(" ") + names[b];
            rt_note("diffs: kind %d: %6.2f %% %7.1f vertices each:%s", k, 100.0 * (double)v[i].second.first / (double)s.calls, (double)v[i].second.second / (double)v[i].second.first, w.empty() ? " nothing" : w.c_str());
        }
        s = Diffs{};
    }
}
// ---- draws joined. The game sends a piece of a model as strips and then a few single triangles, with the same state: half
// to two thirds of all draws differ from the one before only in that. They become one draw of strips, begun anew at 0xFFFF,
// the single triangles as strips of three, all in the same order. (As a list of triangles, with every strip taken apart, an
// Adreno 650 needed 2.6 ms more for a frame of 850 draws than for all of them apart.) A draw that stays alone goes out as it came.
struct Held { uint8_t prim; uint32_t from, pieces, first, vertices; };       // from, pieces: of held_counts
std::vector<Held> held_list;
std::vector<uint32_t> held_counts;
Put held_put;
bool join_on = true;                                     // vkgl_joining
void draw_alone(Put& q, const Held& h) {
    auto draw = [&](VkPrimitiveTopology t, bool restart, VkBuffer ix, uint32_t count, uint32_t from, size_t base) {
        q.topo = (int)t; q.restart = restart; q.ix = ix;
        q.count = parts_on & 8 ? std::min(count, 3u) : count; q.from = from; q.base = (int32_t)base;
        if (parts_on & 32) diff_count(q);
        pen(q);
    };
    // the pieces lie one after another, so one call is enough unless a list ends in the middle
    const uint32_t* counts = &held_counts[h.from];
    int each = 0;                                        // vertices a primitive, of a list
    VkPrimitiveTopology t;
    switch (h.prim) {
    case 0x80: case 0x88: each = 4; t = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; break;
    case 0x90: each = 3; t = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; break;
    case 0x98: t = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; break;
    case 0xA0: t = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN; break;
    case 0xA8: each = 2; t = VK_PRIMITIVE_TOPOLOGY_LINE_LIST; break;
    case 0xB0: t = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP; break;
    default: each = 1; t = VK_PRIMITIVE_TOPOLOGY_POINT_LIST; break;
    }
    for (size_t i = 0, first = h.first; i < h.pieces;) {
        size_t e = i + 1;
        uint32_t total = counts[i];
        const uint32_t most = each == 4 ? 65536 : 65535;
        for (; e < h.pieces && total + counts[e] < most && (!each || total % (uint32_t)each == 0); ++e) total += counts[e];
        ++part_now.draws; part_now.verts += total;
        if (each == 4) {
            for (uint32_t done = 0; done < total / 4; done += 65536 / 4)
                draw(t, false, quad_ix.b, std::min(total / 4 - done, 65536u / 4) * 6, 0, first + done * 4);
        } else if (each || e == i + 1) draw(t, false, VK_NULL_HANDLE, total, (uint32_t)first, 0);
        else {
            const Joined& j = joins.get(&counts[i], e - i, total);
            draw(t, true, joins.buf.b, j.count, j.at, first);
        }
        first += total;
        i = e;
    }
}
uint32_t triangles(uint8_t prim, uint32_t n) { return prim <= 0x88 ? n / 4 * 2 : prim == 0x90 ? n / 3 : n < 3 ? 0 : n - 2; }
uint32_t strips_room(uint8_t prim, uint32_t n) { return prim == 0x98 ? n + 1 : 4 * triangles(prim, n); }
uint16_t* strips_out(uint16_t* p, uint8_t prim, uint32_t v, uint32_t n) {
    if (prim == 0x98) { for (uint32_t i = 0; i < n; ++i) p[i] = (uint16_t)(v + i); p[n] = 0xFFFF; return p + n + 1; }
    const uint32_t k = triangles(prim, n);
    for (uint32_t i = 0; i < k; ++i, p += 4) {
        if (prim <= 0x88) { const uint32_t q = v + i / 2 * 4; p[0] = (uint16_t)q; p[1] = (uint16_t)(q + 1 + (i & 1)); p[2] = (uint16_t)(q + 2 + (i & 1)); }
        else if (prim == 0x90) { p[0] = (uint16_t)(v + 3 * i); p[1] = (uint16_t)(v + 3 * i + 1); p[2] = (uint16_t)(v + 3 * i + 2); }
        else { p[0] = (uint16_t)(v + i + 1); p[1] = (uint16_t)(v + i + 2); p[2] = (uint16_t)v; }
        p[3] = 0xFFFF;
    }
    return p;
}
uint64_t joined_draws = 0;                               // left out by it
void draws_out() {
    held_draws = false;
    Put& q = held_put;
    if (held_list.size() == 1) draw_alone(q, held_list[0]);
    else {
        const uint32_t base = held_list[0].first;
        size_t n = 0, at;
        for (const Held& h : held_list) for (uint32_t i = 0; i < h.pieces; ++i) n += strips_room(h.prim, held_counts[h.from + i]);
        if (n) {
            Buf& b = streams[MAIN].s->ix.room(n * 2, 4, at);
            auto* p = reinterpret_cast<uint16_t*>(b.p + at);
            for (const Held& h : held_list) {
                uint32_t v = h.first - base;
                for (uint32_t i = 0; i < h.pieces; ++i) { const uint32_t k = held_counts[h.from + i]; p = strips_out(p, h.prim, v, k); v += k; }
                part_now.verts += h.vertices;
            }
            ++part_now.draws;
            q.topo = (int)VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; q.restart = true; q.ix = b.b;
            q.count = parts_on & 8 ? 3 : (uint32_t)n; q.from = (uint32_t)(at / 2); q.base = (int32_t)base;
            if (parts_on & 32) diff_count(q);
            pen(q);
        }
        joined_draws += held_list.size() - 1;
    }
    held_list.clear();
    held_counts.clear();
}
// WIIKIT_JOINTEST: joins what may not be joined (wrong pictures), to see what tables with an index would save at the very most:
// 1: draws with other matrices, 3: with other textures and settings too, all but the program
const int join_test = std::getenv("WIIKIT_JOINTEST") ? std::atoi(std::getenv("WIIKIT_JOINTEST")) : 0;
bool same_state(const Put& a, const Put& b) {
    return a.cb == b.cb && a.pipe == b.pipe && (a.uni == b.uni || join_test) && ((a.tex == b.tex && a.at[0] == b.at[0] && a.at[1] == b.at[1]) || join_test & 2) && ((a.mat == b.mat && a.mat_at == b.mat_at) || join_test & 1) &&
           a.vtx == b.vtx && !std::memcmp(&a.view, &b.view, sizeof a.view) && !std::memcmp(&a.cut, &b.cut, sizeof a.cut) &&
           a.cull == b.cull && a.ztest == b.ztest && a.zwrite == b.zwrite && a.zfunc == b.zfunc;
}
}  // namespace
void vkgl_draw(const VkglDraw& d) {
    const bool tri = d.prim < 0xA8;
    static std::vector<uint32_t> counts;
    counts.resize(d.pieces);
    std::memcpy(counts.data(), d.counts, (size_t)d.pieces * 4);
    Slot& s = begin(MAIN);
    ++draws_open;
    pass_begin(d.fbo, false);

    // ---- the pipeline
    const uint32_t cm = d.cmode, zm = d.zmode, cull = d.cull;
    PipeKey key{};
    key.cls = tri ? 2 : d.prim == 0xB8 ? 0 : 1;
    key.small = (uint8_t)(d.small | !pass_depth << 1);
    key.rgb = cm >> 3 & 1;
    key.a = (cm >> 4 & 1) && d.has_alpha;
    if (cm & 1) {
        if (cm >> 11 & 1) { key.mode = 2; key.sf = key.df = VK_BLEND_FACTOR_ONE; }
        else {
            const uint32_t sf = cm >> 8 & 7, df = cm >> 5 & 7;
            // the second colour only where the alpha that blends is not the alpha that is written
            const bool dual = has_dual && (d.dstalpha >> 8 & 1) && (sf == 4 || sf == 5 || (df >= 2 && df <= 5));
            const VkBlendFactor da = d.has_alpha ? VK_BLEND_FACTOR_DST_ALPHA : VK_BLEND_FACTOR_ONE, ida = d.has_alpha ? VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA : VK_BLEND_FACTOR_ZERO;
            const VkBlendFactor sa = dual ? VK_BLEND_FACTOR_SRC1_ALPHA : VK_BLEND_FACTOR_SRC_ALPHA, isa = dual ? VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            const VkBlendFactor src[8] = {VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, sa, isa, da, ida};
            const VkBlendFactor dst[8] = {VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, dual ? VK_BLEND_FACTOR_SRC1_COLOR : VK_BLEND_FACTOR_SRC_COLOR,
                                          dual ? VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR : VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, sa, isa, da, ida};
            key.mode = 1; key.sf = (uint8_t)src[sf]; key.df = (uint8_t)dst[df];
        }
    } else if (cm >> 1 & 1) {
        const uint32_t op = cm >> 12 & 15;               // GX counts them as Vulkan does; 3 is a plain copy
        if (op != 3 && has_logic) { key.mode = 3; key.op = (uint8_t)op; }
    }
    nothing_to_blend(key);
    key.prog = d.prog;
    static PipeKey last_key{};
    static PipeAt* pipe = nullptr;
    if (!pipe || !(key == last_key)) { pipe = pipe_for(key); last_key = key; }

    // ---- its vertices
    const size_t vsz = d.small ? sizeof(SVtx) : sizeof(GVtx);
    VkBuffer vb;
    size_t at;
    if (d.block) { vb = (VkBuffer)d.block->buffer; at = d.offset; }
    else {
        Buf& b = s.data.room((size_t)d.vertices * vsz, vsz, at);
        std::memcpy(b.p + at, d.own, (size_t)d.vertices * vsz);
        vb = b.b;
    }
    const uint32_t base = (uint32_t)(at / vsz);

    Put q{};
    q.cb = s.cb; q.pipe = pipe;
    if (general_way == 2 || (general_way && !pipe->second.p.load(std::memory_order_relaxed))) [[unlikely]] q.general = pipe_general(key, q.packed);
    q.uni = uni_set; q.tex = tex_set; q.mat = mat_set; q.at[0] = uni_at[0]; q.at[1] = uni_at[1]; q.mat_at = mat_at;
    q.vtx = vb;
    q.view = {d.view[0], d.view[1], d.view[2], d.view[3], 0, gx_depth_far(zm)};
    q.cut = {{d.cut[0], d.cut[1]}, {parts_on & 4 ? 1u : (uint32_t)d.cut[2], parts_on & 4 ? 1u : (uint32_t)d.cut[3]}};
    q.cull = tri && cull ? (cull == 1 ? (int)VK_CULL_MODE_BACK_BIT : (int)VK_CULL_MODE_FRONT_BIT) : 0;
    // "always" and nothing written: no test
    q.ztest = (zm & 1) && (idle_tests || (zm >> 4 & 1) || (zm >> 1 & 7) != 7); q.zwrite = (int)(zm >> 4 & 1); q.zfunc = (int)(zm >> 1 & 7);
    // ---- joined with the one before, or the first of the next
    const uint32_t total = d.vertices;
    if (held_draws) {
        const Held& h = held_list[0];
        if (!(tri && join_on && held_list[0].prim < 0xA8 && same_state(q, held_put) && base >= h.first && base + total - h.first <= 65535)) draws_out();
    }
    if (!held_draws) held_put = q;
    held_list.push_back({d.prim, (uint32_t)held_counts.size(), d.pieces, base, total});
    held_counts.insert(held_counts.end(), counts.begin(), counts.end());
    held_draws = true;
    if (!tri || !join_on) draws_out();
}
void vkgl_joining(bool on) { join_on = on; }
int copy_way = 1;                                        // vkgl_copies
void vkgl_copies(int way) { copy_way = way; }
void vkgl_idle_tests(bool on) { idle_tests = on; }
void vkgl_copy(GLuint fbo, GLuint to, int w, int h, int x, int y, bool half, int fmt, bool depth, int intensity, bool has_alpha, float step) {
    const GLuint from = depth ? fbos[fbo].dep : fbos[fbo].col;
    Slot& s = begin(MAIN);
    Tex &f = tex_of(from), &t = tex_of(to);
    settle(from);
    settle(to);
    if (!f.img.i) return;
    Img& im = ready(t, USE_TARGET);
    f.img.touched[MAIN] = im.touched[MAIN] = streams[MAIN].serial;
    VkImageMemoryBarrier2 b[2] = {to_read(f.img),
                                  barrier(im, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, false)};
    std::array<int32_t, 6> kind{};
    if (depth) step = 0;
    if (copy_way) kind = {step > 0 ? 2 : 1, half, fmt, depth, intensity != 0, has_alpha};
    static std::map<std::array<int32_t, 6>, VkPipeline> copies;
    VkPipeline& p = copies[kind];
    if (!p) {
        VkSpecializationMapEntry e[6];
        for (uint32_t n = 0; n < 6; ++n) e[n] = {n, n * 4, 4};
        const VkSpecializationInfo fixed{6, e, sizeof kind, kind.data()};
        VkPipelineColorBlendAttachmentState ba{};
        ba.colorWriteMask = 15;
        p = pipe_make(shader_module(COPY_VS, false).m, shader_module(COPY_FS, true).m, copy_pl, NO_VERTICES, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, ba, -1, false, RGBA, &fixed);
    }
    const std::array<int32_t, 8> pc = {x, y, half, (int32_t)(step * 256 + 0.5f), fmt, depth, intensity, has_alpha};
    SetKey k;
    k.k[0] = (uint64_t)(depth ? dummy.v : f.img.v); k.k[2] = (uint64_t)(depth ? f.img.v : dummy.v);
    k.k[1] = k.k[3] = (uint64_t)sampler(step > 0 ? SMOOTH : 0, 0);
    const VkDescriptorSet set = images_set(s, k, 2);
    pen([cb = s.cb, both = std::to_array(b), v = im.v, w, h, pc, set, pipe = p] {
        barriers(cb, both.data(), 2);
        begin_plain(cb, v, w, h, VK_ATTACHMENT_LOAD_OP_DONT_CARE);
        vkCmdPushConstants(cb, copy_pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, pc.data());
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, copy_pl, 0, 1, &set, 0, nullptr);
        plain_draw(cb, pipe, {0, 0, (float)w, (float)h, 0, 1}, {{0, 0}, {(uint32_t)w, (uint32_t)h}});
        vkCmdEndRendering(cb);
        unbind();
    });
    if (parts_on) part_mark(s, {0x1000 | fmt | half << 4 | depth << 5 | (intensity != 0) << 6 | has_alpha << 7, w, h, 1, 3});
    t.efb = false;
    settled(s.cb, t);
    if (split && draws_open >= (uint32_t)split) send(MAIN, main_kind);      // no pass is open here: nothing has to be loaded again
}
void vkgl_submit(int kind) { if (streams[MAIN].open) send(MAIN, kind); }
void vkgl_kind(int kind) { main_kind = kind; }
bool vkgl_bc1() { return has_bc; }
void vkgl_split(int draws) { split = draws; }
void vkgl_apart(bool on) { hand_apart = on; }
double vkgl_waited() { return std::exchange(waited_ms, 0.0); }
void vkgl_chip(double ms[3]) { for (int i = 0; i < 3; ++i) ms[i] = std::exchange(chip_all[i], 0.0); }
void vkgl_report(double s, int tried) {
    part_report();
    if (parts_on & 32) diff_report();
    std::sort(chip_spans.begin(), chip_spans.end());
    uint64_t busy = 0, idle = 0, to = 0;
    for (const auto& [a, b] : chip_spans) {
        if (to && a > to) idle += a - to;
        if (b > to) { busy += b - std::max(a, to); to = b; }
    }
    chip_spans.clear();
    rt_note("vulkan: a second: waited for a free submission %.1f ms, the screen's %.1f, an image %.1f; %d submissions in %.1f ms, pictures handed over in %.1f ms, waited for that %.1f; the chip worked %.0f ms, had nothing %.0f ms; the pen %.0f ms, waited for %.1f; passes that load no colour %d, no depth %d; try %d",
        waits.main / s, waits.side / s, waits.acquire / s, (int)(waits.submits / s), (double)submit_ns.exchange(0) / 1e6 / s, waits.hand / s, waits.late / s, (double)busy * tick_ns / 1e6 / s, (double)idle * tick_ns / 1e6 / s, (double)pen_ns.exchange(0) / 1e6 / s, std::exchange(pen_waited, 0.0) / s, (int)(waits.over / s), (int)(waits.shallow / s), tried);
    waits = Waits{};
    if (sent_up.bytes >= 4u << 20) rt_note("vulkan: textures sent up: %.1f MB, images %.1f ms, copying %.1f; the longest submission %.1f ms", (double)sent_up.bytes / 1048576.0, sent_up.images, sent_up.copy, (double)submit_most.exchange(0) / 1e6);
    sent_up = {};
    submit_most = 0;
    if (const uint32_t n = general_draws.exchange(0)) rt_note("vulkan: %.0f draws a second by the general effect, their own were still being made", (double)n / s);
}

void vkgl_present_begin() { cur = SIDE; shown = Shown{}; }
void vkgl_show(GLuint tex, int x, int y, int w, int h, int ww, int wh) { shown = {tex, x, y, w, h, ww, wh}; }
bool vkgl_present() {
    bool done = false;
    auto told = [](VkResult r) {
        if (r == VK_ERROR_OUT_OF_DATE_KHR) chain_old = true;
        else if (r == VK_SUBOPTIMAL_KHR) chain_check();
        else if (r == VK_ERROR_SURFACE_LOST_KHR) surface_drop();
        else if (r != VK_SUCCESS) die("the screen takes no image", r);
    };
    told(hand_wait());
    for (int tries = 0; tries < 2 && !done; ++tries) {
        if ((!chain || chain_old) && !chain_make()) break;
        begin(SIDE);                                     // (its slot's last submission is done, and with it the semaphore)
        const VkSemaphore mine = got[streams[SIDE].no];
        uint32_t i = 0;
        const auto t0 = Clock::now();
        VkResult r = vkAcquireNextImageKHR(dev, chain, 200000000ull, mine, VK_NULL_HANDLE, &i);
        const double w = ms_since(t0);
        waits.acquire += w;
        waited_ms += w;
        if (r == VK_ERROR_OUT_OF_DATE_KHR) { chain_old = true; continue; }
        if (r == VK_ERROR_SURFACE_LOST_KHR) { surface_drop(); continue; }
        if (r == VK_TIMEOUT || r == VK_NOT_READY) break;                                // the screen takes none now: the next one
        if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) die("the screen gives no image", r);
        if (r == VK_SUBOPTIMAL_KHR) chain_check();
        if (shown.tex) {
            Tex& t = tex_of(shown.tex);
            if (t.img.i) touch(t.img); else shown.tex = 0;
        }
        VkCommandBuffer cb = streams[SIDE].s->cb;
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        b.dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        b.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = faces[i].i;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        barriers(cb, &b, 1);
        show(cb, faces[i].v, chain_format, chain_w, chain_h, turned, false);
        b.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        b.dstStageMask = VK_PIPELINE_STAGE_2_NONE; b.dstAccessMask = 0;
        b.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        b.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        barriers(cb, &b, 1);
        screen_got = mine;
        screen_ready = faces[i].ready;
        send(SIDE, 2);
        done = true;
        if (hand_apart && queue_hand) { hand_start(faces[i].ready, i); continue; }
        const auto t1 = Clock::now();
        pen_wait();
        r = hand_over(queue, chain, faces[i].ready, i);
        waits.hand += ms_since(t1);
        told(r);
    }
    if (streams[SIDE].open) send(SIDE, 2);               // what else was recorded for it
    cur = MAIN;
    return done;
}
// The second screen: all that belongs to the first one stands a second time, and the two change places for the time of a picture.
struct { SDL_Window* window = nullptr; VkSurfaceKHR surface = VK_NULL_HANDLE; VkSwapchainKHR chain = VK_NULL_HANDLE; VkFormat format = VK_FORMAT_UNDEFINED; VkSurfaceTransformFlagBitsKHR turned = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR; int w = 0, h = 0; bool old = false; VkSurfaceCapabilitiesKHR caps; std::vector<Face> faces; } second;
void change_places() {
    at_second = !at_second;
    std::swap(window, second.window); std::swap(surface, second.surface); std::swap(chain, second.chain); std::swap(chain_format, second.format); std::swap(turned, second.turned);
    std::swap(chain_w, second.w); std::swap(chain_h, second.h); std::swap(chain_old, second.old); std::swap(chain_caps, second.caps); std::swap(faces, second.faces);
}
bool vkgl_present_below(void* to, int ww, int wh, GLuint tex) {
    SDL_Window* w = static_cast<SDL_Window*>(to);
    second_w = ww; second_h = wh;
    if (asleep || (!w && !second.window)) return false;
    change_places();
    if (window != w) { surface_drop(); window = w; }
    bool done = false;
    if (w) {
        vkgl_present_begin();
        if (ww > 0 && wh > 0) { vkgl_show(tex, 0, 0, ww, wh, ww, wh); done = vkgl_present(); }
        cur = MAIN;
    }
    change_places();
    return done;
}
void vkgl_wake() { asleep = false; }
void vkgl_sleep() {
    if (!dev) return;
    asleep = true;
    if (streams[SIDE].open) send(SIDE, 2);
    surface_drop();
    if (second.surface) { change_places(); surface_drop(); change_places(); }
    cache_save();
}
bool vkgl_awake() { return !asleep && surface_make(); }

void vkgl_block(VtxBlock& b) {
    const Buf m = buf_make(b.size, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true);
    b.p = m.p;
    b.buffer = (uint64_t)m.b;
    b.memory = (uint64_t)m.m;
}
void vkgl_level(GLuint tex, int level, int w, int h, uint64_t buffer, size_t at) { level_up(tex, level, w, h, nullptr, (VkBuffer)buffer, at); }
uint64_t vkgl_now() { return streams[MAIN].serial; }
uint64_t vkgl_done() { uint64_t v = 0; vkGetSemaphoreCounterValue(dev, streams[MAIN].line, &v); return v; }
void vkgl_times(double ms[3]) { for (int i = 0; i < 3; ++i) { ms[i] += chip_ms[i]; chip_ms[i] = 0; } }

bool vkgl_pack(const std::vector<std::string>& lists, const std::string& to, bool (*source)(const std::string&, std::string&, std::string&)) {
    { std::lock_guard<std::mutex> lk(spv_mx); spv_open(to, true); if (spv_own < 0) return false; }
    if (const Program& g = programs[0]; !g.vs.empty()) {  // the general effect, for each kind of state
        const Handed h = handed(g.fs);
        for (bool k : {false, true}) { translate(vertex_code(g.vs, k, h), false); translate(fragment_code(g.fs, k, h), true); }
    }
    std::vector<std::string> all;
    std::unordered_set<std::string> seen;
    for (const std::string& path : lists)
        for (const std::string& l : lines_of(path)) if (std::string p = l.substr(0, l.find('|')); seen.insert(p).second) all.push_back(std::move(p));
    std::atomic<size_t> next{0}, n{0};
    std::vector<std::thread> crew;
    for (int k = 0; k < 4; ++k)
        crew.emplace_back([&] {
            std::string vs, fs;
            for (size_t i; (i = next++) < all.size();) if (source(all[i], vs, fs)) { translate_all(vs, fs); ++n; }
        });
    for (std::thread& t : crew) t.join();
    say("%zu programs, %zu shaders in %s", n.load(), spv_known.size(), to.c_str());
    return n > 0;
}
