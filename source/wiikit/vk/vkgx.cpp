// wiikit — the GX record drawn with Vulkan 1.3 (vkgx.h).
//
// What differs from the OpenGL renderer (video.cpp), which it follows draw by draw:
//   - A frame is two command buffers, sent together: first all texture uploads,
//     then the draws. No upload splits a render pass; a texture that a draw of
//     this frame has read already gets a new image instead.
//   - Vertices, uniforms and uploads go straight into buffers of the frame's
//     own, written again when the chip is done with that frame.
//   - Clears of the whole EFB become the next pass's load operation.
//   - Only what the blending asks for goes into the shader's second colour.
//   - The program is looked up again only when a register that shapes it changed.
#define VK_NO_PROTOTYPES
#include "vkgx.h"
#include "video.h"
#include "gl.h"
#include <vulkan/vulkan.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#ifndef VKGX_NO_SHADERC
#include <shaderc/shaderc.h>
#endif
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

std::string gx_shader_key(const uint32_t* bp, const uint32_t* xf, uint8_t vflags);
void gx_shader_gen(const uint32_t* bp, const uint32_t* xf, uint8_t vflags, std::string& vs, std::string& fs);

namespace {

using Clock = std::chrono::steady_clock;
double ms_since(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

void say(const char* f, ...) {
    va_list ap;
    va_start(ap, f);
    std::fputs("vkgx: ", stderr);
    std::vfprintf(stderr, f, ap);
    std::fputc('\n', stderr);
    va_end(ap);
}
[[noreturn]] void die(const char* what, long r = 0) {
    say("%s (%ld)", what, r);
    std::fflush(stderr);
    std::_Exit(1);
}
#define VK(call) do { VkResult r_ = (call); if (r_ != VK_SUCCESS) die(#call, r_); } while (0)

// ---- the driver's functions ---------------------------------------------------------------------
#define I_FUNCS(X)                                                                                  \
    X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties2) X(vkGetPhysicalDeviceFeatures2) \
    X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceQueueFamilyProperties)              \
    X(vkCreateDevice) X(vkGetDeviceProcAddr)
#define D_FUNCS(X)                                                                                  \
    X(vkGetDeviceQueue) X(vkCreateCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer)  \
    X(vkEndCommandBuffer) X(vkResetCommandPool) X(vkQueueSubmit2) X(vkCreateFence)                  \
    X(vkWaitForFences) X(vkResetFences) X(vkDeviceWaitIdle) X(vkAllocateMemory) X(vkFreeMemory)     \
    X(vkMapMemory) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements)            \
    X(vkBindBufferMemory) X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements)        \
    X(vkBindImageMemory) X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateSampler)              \
    X(vkCreateShaderModule) X(vkCreateDescriptorSetLayout) X(vkCreatePipelineLayout)                \
    X(vkCreateDescriptorPool) X(vkResetDescriptorPool) X(vkAllocateDescriptorSets)                  \
    X(vkUpdateDescriptorSets) X(vkCreateGraphicsPipelines) X(vkCreatePipelineCache)                 \
    X(vkGetPipelineCacheData) X(vkCreateQueryPool) X(vkGetQueryPoolResults) X(vkCmdResetQueryPool)  \
    X(vkCmdWriteTimestamp2) X(vkCmdPipelineBarrier2) X(vkCmdBeginRendering) X(vkCmdEndRendering)    \
    X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdBindVertexBuffers)                       \
    X(vkCmdBindIndexBuffer) X(vkCmdDraw) X(vkCmdDrawIndexed) X(vkCmdSetViewport)                    \
    X(vkCmdSetScissor) X(vkCmdSetCullMode) X(vkCmdSetDepthTestEnable) X(vkCmdSetDepthWriteEnable)   \
    X(vkCmdSetDepthCompareOp) X(vkCmdSetPrimitiveTopology) X(vkCmdSetPrimitiveRestartEnable)        \
    X(vkCmdClearAttachments) X(vkCmdBlitImage) X(vkCmdCopyImage) X(vkCmdCopyBufferToImage)          \
    X(vkCmdCopyImageToBuffer) X(vkCmdPushConstants)
#define DEFINE(n) PFN_##n n = nullptr;
I_FUNCS(DEFINE)
D_FUNCS(DEFINE)
#undef DEFINE

VkGxOptions opt;
VkGxStats cnt;
uint64_t faults = 0;
VkInstance inst;
VkPhysicalDevice phys;
VkDevice dev;
VkQueue queue;
uint32_t family = 0;
VkPhysicalDeviceMemoryProperties mem_props;
VkPhysicalDeviceLimits limits;
bool has_dual = false, has_logic = false, unified = false;
double tick_ns = 1;
VkPipelineCache pipe_cache;

VKAPI_ATTR VkBool32 VKAPI_CALL on_message(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT,
                                          const VkDebugUtilsMessengerCallbackDataEXT* d, void*) {
    ++faults;
    if (faults <= 20) say("%s: %s", sev & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT ? "error" : "warning", d->pMessage);
    return VK_FALSE;
}

// To compare, VKGX_OLD holds what is left as it was: 1 discard as "demote", 2 everything handed from vertex
// to fragment, 4 every vertex attribute declared, 8 the vertices in the first memory that fits
const unsigned old_way = std::getenv("VKGX_OLD") ? (unsigned)std::atoi(std::getenv("VKGX_OLD")) : 0;

uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags need, VkMemoryPropertyFlags like = 0) {
    for (VkMemoryPropertyFlags want : {need | like, need})
        for (uint32_t i = 0; i < mem_props.memoryTypeCount; ++i)
            if (bits >> i & 1 && (mem_props.memoryTypes[i].propertyFlags & want) == want) return i;
    die("no memory of the kind needed");
}

// ---- images: memory in blocks, cut first fit ----------------------------------------------------------
struct Hole { VkDeviceSize at, n; };
struct Block { VkDeviceMemory m; uint32_t type; std::vector<Hole> free; };
struct Mem { int block = -1; VkDeviceSize at = 0, n = 0; };
std::vector<Block> blocks;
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
        VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, std::max<VkDeviceSize>(r.size, 64u << 20), type};
        Block b{};
        VK(vkAllocateMemory(dev, &a, nullptr, &b.m));
        b.type = type;
        b.free.push_back({0, a.allocationSize});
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
    uint64_t touched = 0;                                // the frame whose commands last named it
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

// ---- buffers the processor writes -----------------------------------------------------------------------
struct Buf { VkBuffer b = VK_NULL_HANDLE; VkDeviceMemory m = VK_NULL_HANDLE; uint8_t* p = nullptr; size_t size = 0; VkDescriptorSet set = VK_NULL_HANDLE; };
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
                                 read ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT : !unified ? 0 : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | (old_way & 8 ? 0 : VK_MEMORY_PROPERTY_HOST_CACHED_BIT));
    VK(vkAllocateMemory(dev, &a, nullptr, &b.m));
    VK(vkBindBufferMemory(dev, b.b, b.m, 0));
    void* p;
    VK(vkMapMemory(dev, b.m, 0, VK_WHOLE_SIZE, 0, &p));
    b.p = static_cast<uint8_t*>(p);
    return b;
}
struct Ring {
    size_t block;
    VkBufferUsageFlags use;
    std::vector<Buf> bufs;
    size_t cur = 0, off = 0;
    void start() { cur = off = 0; }
    bool fits(size_t n, size_t align) const { return cur < bufs.size() && (off + align - 1) / align * align + n <= bufs[cur].size; }
    // room for n bytes at a multiple of align; what is written there is the chip's until the frame's fence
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

// ---- a frame's own things ----------------------------------------------------------------------------
constexpr int SLOTS = 2;
struct SetKey {
    std::array<uint64_t, 16> k{};                        // view and sampler of each map
    bool operator==(const SetKey& o) const { return k == o.k; }
};
struct SetHash { size_t operator()(const SetKey& s) const { uint64_t h = 0; for (uint64_t v : s.k) h = (h ^ v) * 0x9E3779B97F4A7C15ull, h ^= h >> 29; return (size_t)h; } };
struct Slot {
    VkCommandPool pool;
    VkCommandBuffer up, cb;
    VkFence fence;
    VkQueryPool q;
    bool sent = false;
    Ring data{32u << 20, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, {}};
    Ring uni{8u << 20, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, {}};
    std::vector<Img> trash;
    std::vector<VkDescriptorPool> pools;
    size_t pool_now = 0, pool_used = 0;
    std::unordered_map<SetKey, VkDescriptorSet, SetHash> sets;
} slots[SLOTS];
Slot* s = nullptr;
int slot_no = 0;
uint64_t serial = 1;                                     // of the frame being recorded; an Img's touched
bool open_ = false;

VkDescriptorSetLayout uni_layout, tex_layout, copy_layout;
VkPipelineLayout draw_pl, copy_pl;
VkDescriptorPool fixed_pool;
constexpr uint32_t SETS_A_POOL = 1024;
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
constexpr VkPipelineStageFlags2 FRAG = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
constexpr VkAccessFlags2 SAMPLED = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
constexpr VkImageLayout READ = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

// ---- GX state, as the record left it ------------------------------------------------------------------
constexpr int EFB_W = 640, EFB_H = 528;
int Q = 4;
int px(int v) { return v * Q / 4; }
uint32_t bp[0x100], xf[0x1058];
int32_t tev_reg[4][4], tev_konst[4][4];
uint64_t map_src[8];
bool xf_dirty = true, ps_dirty = true, prog_dirty = true, tex_dirty = true;
struct PSUniforms {                                      // gxshader.cpp's uniform block PS (std140), as in video.cpp
    int32_t reg[4][4], konst[4][4], alpha[4];
    float texdim[8][4];
    int32_t indscale[4][4], indmtx[6][4];
    int32_t fogi[4];
    float fogf[4], fogk[3][4];
};
constexpr size_t XF_BYTES = GLES_XF_WORDS * 4;
size_t uni_align = 256;
bool uni_fresh = true;                                   // a new frame: nothing of it is in the uniform buffer yet
uint32_t uni_at[2];                                      // the two blocks' places in the uniform buffer now
VkDescriptorSet uni_set = VK_NULL_HANDLE;

std::unordered_map<uint32_t, Img> texs, efb_copies, xfbs;
uint32_t last_xfb = 0;
Img efb_col, efb_dep, dummy;
VkDescriptorSet copy_set[2];                             // with the colours, with the depth: the other is not touched
Buf quad_ix, zeros;
bool in_pass = false;
bool pass_depth = false;                                 // the pass has the depth with it
struct Area {
    int x0 = 1 << 20, y0 = 1 << 20, x1 = 0, y1 = 0;
    bool some() const { return x1 > x0 && y1 > y0; }
    void add(const Area& a) { if (a.some()) { x0 = std::min(x0, a.x0); y0 = std::min(y0, a.y0); x1 = std::max(x1, a.x1); y1 = std::max(y1, a.y1); } }
    bool operator==(const Area&) const = default;
};
struct Clear { bool col = false, dep = false; Area at; VkClearColorValue color{{0, 0, 0, 1}}; float depth = 1; } clear;       // the next pass begins with it
const uint8_t *ahead = nullptr, *ahead_end = nullptr;    // the record from the command on that is being run

struct Upload { VkImage i; VkBuffer from; std::vector<VkBufferImageCopy> parts; };
std::vector<Upload> ups;
std::vector<VkImageMemoryBarrier2> ups_before, ups_after;

// what the command buffer has bound
struct Bound {
    VkPipeline pipe; VkDescriptorSet uni, tex; uint32_t at[2];
    VkBuffer vtx, ix; bool small;
    VkViewport view; VkRect2D cut;
    int cull, ztest, zwrite, zfunc, topo, restart;
} now;
void unbind() { std::memset(&now, 0xFF, sizeof now); now.pipe = VK_NULL_HANDLE; now.uni = now.tex = VK_NULL_HANDLE; now.vtx = now.ix = VK_NULL_HANDLE; }

int32_t s11(uint32_t v) { return (int32_t)((v & 0x7FF) << 21) >> 21; }
int32_t s10(uint32_t v) { return (int32_t)((v & 0x3FF) << 22) >> 22; }
float fx(uint32_t a) { float f; std::memcpy(&f, &xf[a], 4); return f; }

// ---- frames ----------------------------------------------------------------------------------------------
void frame_open() {
    if (open_) return;
    s = &slots[slot_no];
    if (s->sent) {
        auto t0 = Clock::now();
        VK(vkWaitForFences(dev, 1, &s->fence, VK_TRUE, 20000000000ull));
        cnt.wait_ms += ms_since(t0);
        VK(vkResetFences(dev, 1, &s->fence));
        uint64_t t[2];
        if (vkGetQueryPoolResults(dev, s->q, 0, 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && t[1] > t[0]) {
            cnt.gpu_ms += (double)(t[1] - t[0]) * tick_ns / 1e6;
            ++cnt.gpu_frames;
        }
        s->sent = false;
    }
    for (Img& t : s->trash) img_drop(t);
    s->trash.clear();
    VK(vkResetCommandPool(dev, s->pool, 0));
    for (size_t i = 0; i < s->pools.size() && i <= s->pool_now; ++i) VK(vkResetDescriptorPool(dev, s->pools[i], 0));
    s->pool_now = s->pool_used = 0;
    s->sets.clear();
    s->data.start();
    s->uni.start();
    VkCommandBufferBeginInfo b{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
    VK(vkBeginCommandBuffer(s->up, &b));
    VK(vkBeginCommandBuffer(s->cb, &b));
    vkCmdResetQueryPool(s->up, s->q, 0, 2);
    vkCmdWriteTimestamp2(s->up, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, s->q, 0);
    unbind();
    xf_dirty = ps_dirty = tex_dirty = uni_fresh = true;
    open_ = true;
}
void pass_end() { if (in_pass) { vkCmdEndRendering(s->cb); in_pass = false; } }
void frame_send() {
    frame_open();
    pass_end();
    barriers(s->up, ups_before.data(), ups_before.size());
    for (Upload& u : ups)
        vkCmdCopyBufferToImage(s->up, u.from, u.i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, (uint32_t)u.parts.size(), u.parts.data());
    barriers(s->up, ups_after.data(), ups_after.size());
    ups.clear(); ups_before.clear(); ups_after.clear();
    vkCmdWriteTimestamp2(s->cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, s->q, 1);
    VK(vkEndCommandBuffer(s->up));
    VK(vkEndCommandBuffer(s->cb));
    VkCommandBufferSubmitInfo c[2] = {{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, s->up, 0}, {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, s->cb, 0}};
    VkSubmitInfo2 i{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    i.commandBufferInfoCount = 2;
    i.pCommandBufferInfos = c;
    VK(vkQueueSubmit2(queue, 1, &i, s->fence));
    s->sent = true;
    open_ = false;
    slot_no = (slot_no + 1) % SLOTS;
    ++serial;
}

// ---- textures ----------------------------------------------------------------------------------------------
constexpr VkFormat RGBA = VK_FORMAT_R8G8B8A8_UNORM;
void drop_later(Img& t) { if (t.i) s->trash.push_back(t); t = Img{}; }
void upload(Img& t, int w, int h, int levels, const uint8_t* from, VkImageUsageFlags more = 0) {
    frame_open();
    // read by a draw of this frame, or sent once in it already: the uploads all come before the draws, so a new image
    if (t.i && (t.w != w || t.h != h || t.levels != levels || t.touched == serial)) drop_later(t);
    if (!t.i) t = img_make(w, h, levels, RGBA, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | more);
    t.touched = serial;
    size_t n = 0;
    for (int l = 0; l < levels; ++l) n += (size_t)std::max(1, w >> l) * std::max(1, h >> l) * 4;
    size_t at;
    Buf& b = s->data.room(n, 16, at);
    std::memcpy(b.p + at, from, n);
    Upload u{t.i, b.b, {}};
    u.parts.reserve((size_t)levels);
    for (int l = 0; l < levels; ++l) {
        const uint32_t lw = (uint32_t)std::max(1, w >> l), lh = (uint32_t)std::max(1, h >> l);
        u.parts.push_back({at, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, (uint32_t)l, 0, 1}, {0, 0, 0}, {lw, lh, 1}});
        at += (size_t)lw * lh * 4;
    }
    ups_before.push_back(barrier(t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, false));
    ups_after.push_back(barrier(t, READ, FRAG, SAMPLED));
    ups.push_back(std::move(u));
    ++cnt.uploads;
    cnt.upload_bytes += n;
    tex_dirty = true;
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

// ---- shaders ------------------------------------------------------------------------------------------------
const char* COPY_VS = R"(#version 450
void main() {
    vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";
// video.cpp's COPY_FS, with its uniforms as push constants
const char* COPY_FS = R"(#version 450
layout(set = 0, binding = 0) uniform sampler2D efb_color;
layout(set = 0, binding = 1) uniform sampler2D efb_depth;
layout(push_constant) uniform P { ivec4 u_rect; ivec4 u_mode; };
layout(location = 0) out vec4 o;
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
    case 0: o = vec4(q(i, 15.0)); break;
    case 1: case 8: o = vec4(i); break;
    case 2: o = vec4(vec3(q(i, 15.0)), q(c.a, 15.0)); break;
    case 3: o = u_mode.y != 0 ? vec4(c.ggg, c.r) : vec4(vec3(i), c.a); break;
    case 4: o = vec4(q(c.r, 31.0), q(c.g, 63.0), q(c.b, 31.0), 1.0); break;
    case 5: o = c.a >= 0.875 ? vec4(q(c.r, 31.0), q(c.g, 31.0), q(c.b, 31.0), 1.0)
                             : vec4(q(c.r, 15.0), q(c.g, 15.0), q(c.b, 15.0), q(c.a, 7.0)); break;
    case 7: o = vec4(c.a); break;
    case 9: o = vec4(c.g); break;
    case 10: o = vec4(c.b); break;
    case 11: o = vec4(c.rrr, c.g); break;
    case 12: o = u_mode.y != 0 ? vec4(c.bbb, c.g) : vec4(c.ggg, c.b); break;
    default: o = c; break;
    }
}
)";
const char* CLEAR_FS = R"(#version 450
layout(push_constant) uniform P { vec4 color; };
layout(location = 0) out vec4 o;
void main() { o = color; }
)";

void swap(std::string& t, const char* a, const std::string& b, bool must = true) {
    size_t at = t.find(a);
    if (at == std::string::npos) { if (must) { say("the shaders changed: no %s", a); die("a shader cannot be translated"); } return; }
    t.replace(at, std::strlen(a), b);
}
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
        h.col[c] = seen > 1 || old_way & 2;
    }
    for (int k = 0; k < 8; ++k) h.tc[k] = fs.find("v_tc[" + std::to_string(k) + "]", fs.find("void main()")) != std::string::npos || old_way & 2;
    return h;
}
void swap_all(std::string& t, const std::string& a, const std::string& b) { for (size_t at = 0; (at = t.find(a, at)) != std::string::npos; at += b.size()) t.replace(at, a.size(), b); }

std::string vertex_code(std::string t, bool points, const Handed& h) {
    swap(t, "#version 450 core", "#version 450");
    swap(t, "layout(std140, binding = 0) uniform XFMem { uvec4 xf4[0x416]; };",
         "layout(std140, set = 0, binding = 0) uniform XFMem { uvec4 xf4[" + std::to_string(GLES_XF_WORDS / 4) + "]; };");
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
                out += std::to_string(gles_xf((uint32_t)std::strtoul(t.c_str() + i, nullptr, 16))) + "u";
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

// which vertex attributes the translated shader reads (its unused ones are gone, their declarations may not be)
std::unordered_map<VkShaderModule, uint32_t> reads;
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

VkShaderModule shader_module(const std::string& text, bool fragment) {
    // the older target writes "discard" as what it is; the newer one as a demotion, which keeps the pixel at work
    const std::string code = old_way & 1 ? text : text + "// SPIR-V 1.5\n";
    static std::unordered_map<std::string, VkShaderModule> known;
    if (auto it = known.find(code); it != known.end()) return it->second;
    uint64_t h = 0xCBF29CE484222325ull;
    for (unsigned char c : code) h = (h ^ c) * 0x100000001B3ull;
    char name[40];
    std::snprintf(name, sizeof name, "/%016llx.%s.spv", (unsigned long long)h, fragment ? "f" : "v");
    std::vector<uint32_t> words;
    const std::string path = opt.spirv.empty() ? "" : opt.spirv + name;
    if (!path.empty())
        if (FILE* f = std::fopen(path.c_str(), "rb")) {
            uint32_t buf[4096];
            for (size_t n; (n = std::fread(buf, 4, 4096, f)) > 0;) words.insert(words.end(), buf, buf + n);
            std::fclose(f);
        }
    if (words.empty()) {
#ifdef VKGX_NO_SHADERC
        say("no translated shader %s", name + 1);
        die("the folder of translated shaders is not complete");
#else
        static shaderc_compiler_t cc = shaderc_compiler_initialize();
        static shaderc_compile_options_t co = [] {
            auto c = shaderc_compile_options_initialize();
            shaderc_compile_options_set_target_env(c, shaderc_target_env_vulkan, old_way & 1 ? shaderc_env_version_vulkan_1_3 : shaderc_env_version_vulkan_1_2);
            shaderc_compile_options_set_optimization_level(c, shaderc_optimization_level_performance);
            return c;
        }();
        auto r = shaderc_compile_into_spv(cc, code.data(), code.size(), fragment ? shaderc_fragment_shader : shaderc_vertex_shader, "gx", "main", co);
        if (shaderc_result_get_compilation_status(r) != shaderc_compilation_status_success) {
            say("%s\n%s", shaderc_result_get_error_message(r), code.c_str());
            die("a shader does not translate");
        }
        const auto* w = reinterpret_cast<const uint32_t*>(shaderc_result_get_bytes(r));
        words.assign(w, w + shaderc_result_get_length(r) / 4);
        shaderc_result_release(r);
        if (!path.empty())
            if (FILE* f = std::fopen(path.c_str(), "wb")) { std::fwrite(words.data(), 4, words.size(), f); std::fclose(f); }
#endif
    }
    VkShaderModuleCreateInfo c{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, words.size() * 4, words.data()};
    VkShaderModule m;
    VK(vkCreateShaderModule(dev, &c, nullptr, &m));
    if (!fragment) reads[m] = attributes(words);
    known.emplace(code, m);
    return m;
}

struct Program { VkShaderModule v, p, f, f2; std::string vs, fs; };        // p: with a point's size; f2: with the second colour; made when asked for
std::vector<Program> programs;
std::unordered_map<std::string, uint32_t> by_key;
uint32_t program_now = 0;
uint8_t program_flags = 0xFF;
uint32_t program_for(uint8_t vflags) {
    if (!prog_dirty && program_flags == vflags) return program_now;
    std::string key = gx_shader_key(bp, xf, vflags);
    prog_dirty = false;
    program_flags = vflags;
    if (auto it = by_key.find(key); it != by_key.end()) return program_now = it->second;
    static std::unordered_map<std::string, uint32_t> by_source;
    Program p{};
    gx_shader_gen(bp, xf, vflags, p.vs, p.fs);
    auto [it, fresh] = by_source.emplace(p.vs + '\0' + p.fs, (uint32_t)programs.size());
    if (fresh) { programs.push_back(std::move(p)); ++cnt.programs; }
    by_key.emplace(std::move(key), it->second);
    return program_now = it->second;
}
// does a write to this register change the code? (gx_shader_regs)
bool shapes_bp(uint32_t r) {
    return r == 0 || (r >= 0x10 && r < 0x30) || r == 0x42 || (r >= 0xC0 && r < 0xE0) || r == 0xE8 || r == 0xF1 || r == 0xF3 || (r >= 0xF6 && r < 0xFE);
}

struct PipeKey {
    uint32_t prog; uint8_t cls, small, rgb, a, mode, sf, df, op;           // small: 1 the vertices, 2 a pass without depth; mode: 0 none, 1 blend, 2 subtract, 3 logic
    bool operator==(const PipeKey& o) const { return !std::memcmp(this, &o, sizeof o); }
};
static_assert(sizeof(PipeKey) == 12);
struct PipeHash { size_t operator()(const PipeKey& k) const { uint64_t a = 0; uint32_t b; std::memcpy(&a, &k, 8); std::memcpy(&b, (const char*)&k + 8, 4); a = (a ^ (uint64_t)b << 17) * 0x9E3779B97F4A7C15ull; return (size_t)(a ^ a >> 31); } };
std::unordered_map<PipeKey, VkPipeline, PipeHash> pipes;

VkPipeline pipe_make(VkShaderModule vs, VkShaderModule fs, VkPipelineLayout pl, const VkPipelineVertexInputStateCreateInfo& vi, VkPrimitiveTopology topo,
                     const VkPipelineColorBlendAttachmentState& ba, int logic, bool depth) {
    VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT; st[0].module = vs; st[0].pName = "main";
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[1].module = fs; st[1].pName = "main";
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
    const VkFormat f = RGBA;
    VkPipelineRenderingCreateInfo r{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    r.colorAttachmentCount = 1;
    r.pColorAttachmentFormats = &f;
    if (depth) r.depthAttachmentFormat = VK_FORMAT_D32_SFLOAT;
    VkGraphicsPipelineCreateInfo c{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &r};
    c.stageCount = 2; c.pStages = st;
    c.pVertexInputState = &vi; c.pInputAssemblyState = &ia; c.pViewportState = &vp; c.pRasterizationState = &rs;
    c.pMultisampleState = &ms; c.pDepthStencilState = &ds; c.pColorBlendState = &cb; c.pDynamicState = &dy;
    c.layout = pl;
    VkPipeline p;
    VK(vkCreateGraphicsPipelines(dev, pipe_cache, 1, &c, nullptr, &p));
    ++cnt.pipelines;
    return p;
}

VkPipeline pipe_for(const PipeKey& k, bool dual) {
    if (auto it = pipes.find(k); it != pipes.end()) return it->second;
    auto t0 = Clock::now();
    Program& p = programs[k.prog];
    const bool points = k.cls == 0, small = k.small & 1;
    VkShaderModule& v = points ? p.p : p.v;
    VkShaderModule& f = dual ? p.f2 : p.f;
    if (!v) v = shader_module(vertex_code(p.vs, points, handed(p.fs)), false);
    if (!f) f = shader_module(fragment_code(p.fs, dual, handed(p.fs)), true);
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
    for (int i = 0; i < 13; ++i) if (old_way & 4 || reads[v] >> i & 1) read[nread++] = (small ? little : big)[i];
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
    static const VkPrimitiveTopology topo[3] = {VK_PRIMITIVE_TOPOLOGY_POINT_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipeline made = pipe_make(v, f, draw_pl, vi, topo[k.cls], ba, k.mode == 3 ? k.op : -1, !(k.small & 2));
    pipes.emplace(k, made);
    cnt.build_ms += ms_since(t0);
    return made;
}

// ---- passes over the EFB --------------------------------------------------------------------------------
// What is drawn until the next EFB copy: a phone's chip loads and stores the
// pass's area for every pass, and a frame has twenty, most of them small.
template <class T> T rd(const uint8_t*& p) { T v; std::memcpy(&v, p, sizeof v); p += sizeof v; return v; }
struct Coming { Area at; bool known = false, test = false, write = false; };
Coming look_ahead() {
    Coming c;
    uint32_t b20 = bp[0x20], b21 = bp[0x21], b59 = bp[0x59], b40 = bp[0x40];
    float v[6];                                          // the viewport, XF 0x101A on
    std::memcpy(v, &xf[0x101A], sizeof v);
    const float sc = (float)Q / 4;
    for (const uint8_t* p = ahead; p < ahead_end;) {
        switch (*p++) {
        case VC_BP: {
            const uint32_t w = rd<uint32_t>(p), val = w & 0xFFFFFF;
            switch (w >> 24) {
            case 0x20: b20 = val; break;
            case 0x21: b21 = val; break;
            case 0x59: b59 = val; break;
            case 0x40: b40 = val; break;
            case 0x52: c.known = true; return c;
            default: break;
            }
            break;
        }
        case VC_XF: {
            const uint32_t a = rd<uint16_t>(p), n = rd<uint16_t>(p);
            for (uint32_t i = std::max(a, 0x101Au); i < std::min(a + n, 0x1020u); ++i) std::memcpy(&v[i - 0x101A], p + (i - a) * 4, 4);
            p += 4u * n;
            break;
        }
        case VC_DRAW: {
            ++p;
            const uint8_t fl = rd<uint8_t>(p);
            const uint32_t pieces = rd<uint32_t>(p);
            if (fl & VTX_PLACED) p += 4 + 4 * (size_t)pieces;
            else for (uint32_t i = 0; i < pieces; ++i) { const uint32_t n = rd<uint32_t>(p); p += (size_t)n * (fl & VTX_SMALL ? sizeof(SVtx) : sizeof(GVtx)); }
            const int ox = s10(b59) * 2, oy = s10(b59 >> 10) * 2;
            Area a;
            a.x0 = px(std::max((int)(b20 >> 12 & 0x7FF) - ox, 0)); a.y0 = px(std::max((int)(b20 & 0x7FF) - oy, 0));
            a.x1 = px(std::min((int)(b21 >> 12 & 0x7FF) - ox + 1, EFB_W)); a.y1 = px(std::min((int)(b21 & 0x7FF) - oy + 1, EFB_H));
            const float hw = std::fabs(v[0]), hh = std::fabs(v[1]), mx = v[3] - (float)ox, my = v[4] - (float)oy;
            auto in = [](float f) { return (int)std::clamp(f, -4096.0f, 8192.0f); };
            a.x0 = std::max(a.x0, in((mx - hw) * sc) - 2); a.y0 = std::max(a.y0, in((my - hh) * sc) - 2);
            a.x1 = std::min(a.x1, in((mx + hw) * sc) + 2); a.y1 = std::min(a.y1, in((my + hh) * sc) + 2);
            if (!a.some()) break;
            c.at.add(a);
            if (b40 & 1) { c.test = true; c.write |= b40 >> 4 & 1; }
            break;
        }
        case VC_TEXUP: {
            p += 5;
            const int w = rd<uint16_t>(p), h = rd<uint16_t>(p), levels = rd<uint8_t>(p);
            for (int l = 0; l < levels; ++l) p += (size_t)std::max(1, w >> l) * std::max(1, h >> l) * 4;
            break;
        }
        case VC_TEXBIND: case VC_TEXEFB: p += 5; break;
        case VC_TEXDROP: p += 4; break;
        case VC_FRAME: c.known = true; return c;
        default: break;
        }
    }
    return c;                                            // the piece of the record ends first: anything may come
}

// only: no draw comes, the pass is for the clear and what is in `also`
void pass_begin(bool only = false, Area also = {}, bool also_depth = false) {
    frame_open();
    if (in_pass) return;
    const Area all{0, 0, efb_col.w, efb_col.h};
    Coming c;
    static const bool plain = std::getenv("VKGX_WHOLE") != nullptr;       // to compare: every pass whole, with its depth
    if (only) c.known = true; else c = look_ahead();
    if (plain) c.known = false;
    if (!c.known) { c.at = all; c.test = c.write = true; }
    Area a = c.at;
    a.add(also);
    if (clear.col || clear.dep) a.add(clear.at);
    if (!a.some()) a = all;
    if ((clear.col || clear.dep) && a == clear.at) {}     // cleared as it begins
    else {                                               // to the chip's own steps, if the picture has room
        a.x0 = a.x0 / 32 * 32; a.y0 = a.y0 / 16 * 16;
        a.x1 = std::min((a.x1 + 31) / 32 * 32, efb_col.w); a.y1 = std::min((a.y1 + 15) / 16 * 16, efb_col.h);
    }
    const bool begins = a == clear.at;
    pass_depth = c.test || also_depth || clear.dep;
    const bool keeps = c.write || also_depth || clear.dep;
    VkImageMemoryBarrier2 b[2];
    size_t n = 0;
    b[n++] = barrier(efb_col, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                     VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, !(clear.col && begins && a == all));
    if (pass_depth) b[n++] = barrier(efb_dep, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                                     VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, !(clear.dep && begins && a == all));
    barriers(s->cb, b, n);
    VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO}, d{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    ca.imageView = efb_col.v; ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    ca.loadOp = clear.col && begins ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    ca.clearValue.color = clear.color;
    d.imageView = efb_dep.v; d.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    d.loadOp = clear.dep && begins ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    d.storeOp = keeps ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_NONE;
    d.clearValue.depthStencil = {clear.depth, 0};
    VkRenderingInfo r{VK_STRUCTURE_TYPE_RENDERING_INFO};
    r.renderArea = {{a.x0, a.y0}, {(uint32_t)(a.x1 - a.x0), (uint32_t)(a.y1 - a.y0)}};
    r.layerCount = 1;
    r.colorAttachmentCount = 1;
    r.pColorAttachments = &ca;
    if (pass_depth) r.pDepthAttachment = &d;
    vkCmdBeginRendering(s->cb, &r);
    if ((clear.col || clear.dep) && !begins) {
        VkClearAttachment k[2];
        uint32_t m = 0;
        if (clear.col) { k[m].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; k[m].colorAttachment = 0; k[m++].clearValue.color = clear.color; }
        if (clear.dep) { k[m].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT; k[m].colorAttachment = 0; k[m++].clearValue.depthStencil = {clear.depth, 0}; }
        VkClearRect cr{{{clear.at.x0, clear.at.y0}, {(uint32_t)(clear.at.x1 - clear.at.x0), (uint32_t)(clear.at.y1 - clear.at.y0)}}, 0, 1};
        vkCmdClearAttachments(s->cb, m, k, 1, &cr);
    }
    clear.col = clear.dep = false;
    in_pass = true;
    ++cnt.passes;
    cnt.blind += !c.known;
    cnt.with_depth += pass_depth;
    cnt.pixels += (uint64_t)(a.x1 - a.x0) * (uint64_t)(a.y1 - a.y0);
}
// a draw of the whole target with one of the fixed programs: all its state anew, and the next GX draw's too
void plain_draw(VkPipeline p, const VkRect2D& r) {
    VkCommandBuffer cb = s->cb;
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    VkViewport v{0, 0, (float)(r.offset.x + (int)r.extent.width), (float)(r.offset.y + (int)r.extent.height), 0, 1};
    vkCmdSetViewport(cb, 0, 1, &v);
    vkCmdSetScissor(cb, 0, 1, &r);
    vkCmdSetCullMode(cb, VK_CULL_MODE_NONE);
    vkCmdSetDepthTestEnable(cb, VK_FALSE);
    vkCmdSetDepthWriteEnable(cb, VK_FALSE);
    vkCmdSetDepthCompareOp(cb, VK_COMPARE_OP_ALWAYS);
    vkCmdSetPrimitiveTopology(cb, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
    vkCmdSetPrimitiveRestartEnable(cb, VK_FALSE);
    vkCmdDraw(cb, 3, 1, 0, 0);
    unbind();
}
const VkPipelineVertexInputStateCreateInfo NO_VERTICES{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};

void efb_clear(int x, int y, int w, int h) {
    const bool has_alpha = (bp[0x43] & 7) == 1;
    const bool cu = bp[0x41] >> 3 & 1, au = bp[0x41] >> 4 & 1, zu = bp[0x40] >> 4 & 1;
    const bool col = cu || au, rgb = cu, al = au || !has_alpha;
    if (!col && !zu) return;
    VkClearColorValue c{{(bp[0x4F] & 255) / 255.0f, (bp[0x50] >> 8 & 255) / 255.0f, (bp[0x50] & 255) / 255.0f, has_alpha ? (bp[0x4F] >> 8 & 255) / 255.0f : 1.0f}};
    const float z = (float)((bp[0x51] & 0xFFFFFF) / 16777215.0);
    int x0 = std::clamp(px(x), 0, efb_col.w), y0 = std::clamp(px(y), 0, efb_col.h), x1 = std::clamp(px(x + w), 0, efb_col.w), y1 = std::clamp(px(y + h), 0, efb_col.h);
    if (x1 <= x0 || y1 <= y0) return;
    const bool plain = rgb && al;
    const Area at{x0, y0, x1, y1};                       // after a copy: no pass is open, no clear waits
    clear.at = at;
    if (zu) { clear.dep = true; clear.depth = z; }
    if (col && plain) { clear.col = true; clear.color = c; }
    if (!col || plain) return;
    pass_begin(false, at);                               // only some of its channels: drawn
    static VkPipeline p[8] = {};
    const int k = rgb | al << 1 | pass_depth << 2;
    if (!p[k]) {
        VkPipelineColorBlendAttachmentState ba{};
        ba.colorWriteMask = (rgb ? 7u : 0u) | (al ? 8u : 0u);
        p[k] = pipe_make(shader_module(COPY_VS, false), shader_module(CLEAR_FS, true), copy_pl, NO_VERTICES, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, ba, -1, pass_depth);
    }
    vkCmdPushConstants(s->cb, copy_pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16, &c);
    plain_draw(p[k], {{x0, y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}});
}
void efb_copy(uint32_t v) {
    const int x = (int)(bp[0x49] & 0x3FF), y = (int)(bp[0x49] >> 10 & 0x3FF);
    const int w = (int)(bp[0x4A] & 0x3FF) + 1, h = (int)(bp[0x4A] >> 10 & 0x3FF) + 1;
    const uint32_t dest = (bp[0x4B] & 0xFFFFFF) << 5;
    frame_open();
    if (clear.col || clear.dep) pass_begin(true);        // a clear nothing was drawn after yet
    pass_end();
    ++cnt.copies;
    constexpr VkImageUsageFlags use = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    auto ready = [&](Img& t, int tw, int th) {
        if (t.i && (t.w != tw || t.h != th || t.levels != 1)) drop_later(t);
        if (!t.i) { t = img_make(tw, th, 1, RGBA, use); tex_dirty = true; }
        t.touched = serial;
    };
    if (v >> 14 & 1) {                                   // to the XFB
        Img& t = xfbs[dest];
        ready(t, px(w), px(h));
        VkImageMemoryBarrier2 b[2] = {barrier(efb_col, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT),
                                      barrier(t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, false)};
        barriers(s->cb, b, 2);
        const int sw = px(x + w) - px(x), sh = px(y + h) - px(y);
        if (sw == t.w && sh == t.h && px(x) + sw <= efb_col.w && px(y) + sh <= efb_col.h) {
            VkImageCopy c{{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {px(x), px(y), 0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {(uint32_t)sw, (uint32_t)sh, 1}};
            vkCmdCopyImage(s->cb, efb_col.i, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t.i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
        } else {
            VkImageBlit c{{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{px(x), px(y), 0}, {std::min(px(x + w), efb_col.w), std::min(px(y + h), efb_col.h), 1}},
                          {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {t.w, t.h, 1}}};
            vkCmdBlitImage(s->cb, efb_col.i, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t.i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c, VK_FILTER_NEAREST);
        }
        last_xfb = dest;
    } else {                                             // to a texture, through COPY_FS
        const bool half = v >> 9 & 1, depth = (bp[0x43] & 7) == 3;
        const int tw = half ? (w + 1) / 2 : w, th = half ? (h + 1) / 2 : h;
        const uint32_t tpf = v >> 3 & 15, fmt = tpf / 2 + (tpf & 1) * 8;
        Img& t = efb_copies[dest];
        ready(t, std::max(1, px(tw)), std::max(1, px(th)));
        VkImageMemoryBarrier2 b[2] = {barrier(depth ? efb_dep : efb_col, READ, FRAG, SAMPLED),
                                      barrier(t, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, false)};
        barriers(s->cb, b, 2);
        VkRenderingAttachmentInfo c{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        c.imageView = t.v; c.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        c.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; c.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo r{VK_STRUCTURE_TYPE_RENDERING_INFO};
        r.renderArea.extent = {(uint32_t)t.w, (uint32_t)t.h};
        r.layerCount = 1;
        r.colorAttachmentCount = 1;
        r.pColorAttachments = &c;
        vkCmdBeginRendering(s->cb, &r);
        static VkPipeline p = [] {
            VkPipelineColorBlendAttachmentState ba{};
            ba.colorWriteMask = 15;
            return pipe_make(shader_module(COPY_VS, false), shader_module(COPY_FS, true), copy_pl, NO_VERTICES, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, ba, -1, false);
        }();
        const int32_t pc[8] = {px(x), px(y), half, 0, (int32_t)fmt, depth, (int32_t)(v >> 15 & 1), (bp[0x43] & 7) == 1};
        vkCmdPushConstants(s->cb, copy_pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, pc);
        vkCmdBindDescriptorSets(s->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, copy_pl, 0, 1, &copy_set[depth], 0, nullptr);
        plain_draw(p, {{0, 0}, {(uint32_t)t.w, (uint32_t)t.h}});
        vkCmdEndRendering(s->cb);
        VkImageMemoryBarrier2 done = barrier(t, READ, FRAG, SAMPLED);
        barriers(s->cb, &done, 1);
        ++cnt.passes;
    }
    if (v >> 11 & 1) efb_clear(x, y, w, h);
}

void bp_set(uint32_t v) {
    const uint32_t reg = v >> 24, val = v & 0xFFFFFF;
    if (bp[reg] != val) {
        bp[reg] = val;
        ps_dirty = true;
        if (shapes_bp(reg)) prog_dirty = true;
        if (reg == 0 || (reg >= 0x27 && reg < 0x30) || (reg >= 0x80 && reg < 0xC0)) tex_dirty = true;
    }
    if (reg >= 0xE0 && reg < 0xE8) {
        ps_dirty = true;
        int32_t* r = (val >> 23 & 1) ? tev_konst[(reg - 0xE0) / 2] : tev_reg[(reg - 0xE0) / 2];
        if (!(reg & 1)) { r[0] = s11(val); r[3] = s11(val >> 12); }
        else { r[2] = s11(val); r[1] = s11(val >> 12); }
    }
    if (reg == 0x52) efb_copy(val);
}

// ---- draws --------------------------------------------------------------------------------------------------
uint32_t used_maps() {
    uint32_t gen = bp[0x00], used = 0;
    int ntev = (int)(gen >> 10 & 15) + 1, nind = (int)(gen >> 16 & 7);
    for (int i = 0; i < ntev; ++i) {
        uint32_t t = bp[0x28 + i / 2] >> (12 * (i & 1));
        if (t & 0x40) used |= 1u << (t & 7);
    }
    for (int i = 0; i < nind && i < 4; ++i) used |= 1u << (bp[0x27] >> (6 * i) & 7);
    return used;
}

void ps_fill(PSUniforms& u) {                            // video.cpp's set_ps_uniforms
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
    for (int m = 0; m < 3; ++m) {
        uint32_t c0 = bp[0x06 + 3 * m], c1 = bp[0x07 + 3 * m], c2 = bp[0x08 + 3 * m];
        int32_t scale = (int32_t)((c0 >> 22 & 3) | (c1 >> 22 & 3) << 2 | (c2 >> 22 & 3) << 4);
        int32_t r0[4] = {s11(c0), s11(c1), s11(c2), 17 - scale};
        int32_t r1[4] = {s11(c0 >> 11), s11(c1 >> 11), s11(c2 >> 11), 17 - scale};
        std::memcpy(u.indmtx[2 * m], r0, sizeof r0);
        std::memcpy(u.indmtx[2 * m + 1], r1, sizeof r1);
    }
    if (!(bp[0xF1] >> 21 & 7)) return;
    uint32_t a = (bp[0xEE] & 0xFFFFF) << 12, c = (bp[0xF1] & 0xFFFFF) << 12;
    std::memcpy(&u.fogf[0], &a, 4);
    std::memcpy(&u.fogf[1], &c, 4);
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

void uniforms() {
    static PSUniforms last;
    static bool last_ok = false;
    const size_t need = (XF_BYTES + uni_align - 1) / uni_align * uni_align + (sizeof(PSUniforms) + uni_align - 1) / uni_align * uni_align;
    if (!s->uni.fits(need, uni_align) || uni_fresh) { xf_dirty = ps_dirty = true; last_ok = uni_fresh = false; }     // both from one buffer
    PSUniforms u;
    bool ps = ps_dirty;
    if (ps) { ps_fill(u); ps = !last_ok || std::memcmp(&u, &last, sizeof u); }
    ps_dirty = false;
    if (!xf_dirty && !ps) return;
    if (!s->uni.fits(need, uni_align)) {                 // on to the next buffer
        if (s->uni.cur < s->uni.bufs.size()) { ++s->uni.cur; s->uni.off = 0; }
    }
    size_t at;
    if (xf_dirty) {
        Buf& b = s->uni.room(XF_BYTES, uni_align, at);
        auto* w = reinterpret_cast<uint32_t*>(b.p + at);
        for (const GlesXfPart& p : GLES_XF) std::memcpy(w + p.at, &xf[p.from], (p.to - p.from) * 4);
        uni_at[0] = (uint32_t)at;
        xf_dirty = false;
        cnt.uniforms += XF_BYTES;
    }
    if (ps) {
        Buf& b = s->uni.room(sizeof u, uni_align, at);
        std::memcpy(b.p + at, &u, sizeof u);
        uni_at[1] = (uint32_t)at;
        last = u;
        last_ok = true;
        cnt.uniforms += sizeof u;
    }
    Buf& b = s->uni.bufs[s->uni.cur];
    if (!b.set) {
        b.set = set_from(fixed_pool, uni_layout);
        VkDescriptorBufferInfo i[2] = {{b.b, 0, XF_BYTES}, {b.b, 0, sizeof(PSUniforms)}};
        VkWriteDescriptorSet w[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
        for (uint32_t k = 0; k < 2; ++k) { w[k].dstSet = b.set; w[k].dstBinding = k; w[k].descriptorCount = 1; w[k].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; w[k].pBufferInfo = &i[k]; }
        vkUpdateDescriptorSets(dev, 2, w, 0, nullptr);
    }
    uni_set = b.set;
}

VkDescriptorSet textures() {
    static VkDescriptorSet last;
    if (!tex_dirty) return last;
    tex_dirty = false;
    const uint32_t used = used_maps();
    SetKey k;
    for (int m = 0; m < 8; ++m) {
        Img* t = nullptr;
        const int off = (m & 3) + (m >= 4 ? 0x20 : 0);
        if (used >> m & 1) {
            auto& in = map_src[m] >> 32 ? efb_copies : texs;
            auto it = in.find((uint32_t)map_src[m]);
            if (it != in.end() && it->second.i) t = &it->second;
        }
        if (t) t->touched = serial;
        k.k[2 * m] = (uint64_t)(t ? t->v : dummy.v);
        k.k[2 * m + 1] = (uint64_t)(t ? sampler(bp[0x80 + off], bp[0x84 + off]) : sampler(0, 0));
    }
    auto [it, fresh] = s->sets.try_emplace(k);
    if (fresh) {
        if (s->pool_used == SETS_A_POOL) { ++s->pool_now; s->pool_used = 0; }
        if (s->pool_now == s->pools.size()) s->pools.push_back(sets_pool(SETS_A_POOL, SETS_A_POOL * 8, 0));
        ++s->pool_used;
        it->second = set_from(s->pools[s->pool_now], tex_layout);
        VkDescriptorImageInfo i[8];
        for (int m = 0; m < 8; ++m) i[m] = {(VkSampler)k.k[2 * m + 1], (VkImageView)k.k[2 * m], READ};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = it->second;
        w.descriptorCount = 8;
        w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w.pImageInfo = i;
        vkUpdateDescriptorSets(dev, 1, &w, 0, nullptr);
        ++cnt.sets;
    }
    return last = it->second;
}

// The pieces of a draw, a dozen strips on average, joined into one call by an
// index list that starts a new strip at 0xFFFF; the lists depend on the pieces'
// lengths alone, come back every frame, and are written once (gles.cpp).
struct Joined { std::vector<uint32_t> n; uint32_t at, count; };
struct Joins {
    static constexpr uint32_t MAX = 4u << 20;
    std::unordered_multimap<uint64_t, Joined> known;
    Buf buf;
    uint32_t used = 0;
    const Joined& get(const std::vector<uint32_t>& n, uint32_t total) {
        uint64_t h = 1469598103934665603ull;
        for (uint32_t v : n) h = (h ^ v) * 1099511628211ull;
        for (auto [a, b] = known.equal_range(h); a != b; ++a) if (a->second.n == n) return a->second;
        const uint32_t count = total + (uint32_t)n.size() - 1;
        if (!buf.b) buf = buf_make((size_t)MAX * 2, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
        if (used + count > MAX) die("the lists of joined strips are full");       // the trial's captures are short
        auto* p = reinterpret_cast<uint16_t*>(buf.p) + used;
        uint32_t v = 0;
        for (size_t i = 0; i < n.size(); ++i) {
            if (i) *p++ = 0xFFFF;
            for (uint32_t j = 0; j < n[i]; ++j) *p++ = (uint16_t)v++;
        }
        auto it = known.emplace(h, Joined{n, used, count});
        used = (used + count + 1) & ~1u;
        return it->second;
    }
} joins;

Buf placed;                                              // vkgx_place: vertices written where the chip reads them
void draw(uint8_t prim, uint8_t vflags, const uint8_t* pieces, uint32_t npieces) {
    const bool there = vflags & VTX_PLACED;              // then: where the first vertex is, the pieces' counts, and no vertices
    vflags &= (uint8_t)~VTX_PLACED;
    uint32_t where = 0;
    if (there) where = rd<uint32_t>(pieces);
    const bool small = vflags & VTX_SMALL, tri = prim < 0xA8;
    const size_t vsz = small ? sizeof(SVtx) : sizeof(GVtx);
    uint32_t n = 0;
    static std::vector<uint32_t> counts;
    counts.clear();
    for (uint32_t i = 0, k; i < npieces; ++i) {
        std::memcpy(&k, pieces + (there ? 0 : (size_t)n * vsz) + 4 * i, 4);
        counts.push_back(k);
        n += k;
    }
    const uint32_t cull = bp[0x00] >> 14 & 3;
    if (!n || (tri && cull == 3)) return;
    const int offx = s10(bp[0x59]) * 2, offy = s10(bp[0x59] >> 10) * 2;
    int sx0 = (int)(bp[0x20] >> 12 & 0x7FF) - offx, sy0 = (int)(bp[0x20] & 0x7FF) - offy;
    int sx1 = (int)(bp[0x21] >> 12 & 0x7FF) - offx + 1, sy1 = (int)(bp[0x21] & 0x7FF) - offy + 1;
    sx0 = std::max(sx0, 0); sy0 = std::max(sy0, 0); sx1 = std::min(sx1, EFB_W); sy1 = std::min(sy1, EFB_H);
    if (sx1 <= sx0 || sy1 <= sy0) return;
    const float wd = std::fabs(fx(0x101A)), ht = std::fabs(fx(0x101B)), sc = (float)Q / 4;
    const VkViewport view{(fx(0x101D) - wd - (float)offx) * sc, (fx(0x101E) - ht - (float)offy) * sc, 2 * wd * sc, 2 * ht * sc, 0, 1};
    if (!(view.width > 0) || !(view.height > 0)) return;
    const VkRect2D cut{{px(sx0), px(sy0)}, {(uint32_t)(px(sx1) - px(sx0)), (uint32_t)(px(sy1) - px(sy0))}};

    // ---- the pipeline
    const uint32_t cm = bp[0x41], zm = bp[0x40];
    const bool has_alpha = (bp[0x43] & 7) == 1;
    pass_begin();
    PipeKey key{};
    key.cls = tri ? 2 : prim == 0xB8 ? 0 : 1;
    key.small = (uint8_t)(small | !pass_depth << 1);
    key.rgb = cm >> 3 & 1;
    key.a = (cm >> 4 & 1) && has_alpha;
    bool dual = false;
    if (cm & 1) {
        if (cm >> 11 & 1) { key.mode = 2; key.sf = key.df = VK_BLEND_FACTOR_ONE; }
        else {
            const uint32_t sf = cm >> 8 & 7, df = cm >> 5 & 7;
            // the second colour only where the alpha that blends is not the alpha that is written
            const bool two = (bp[0x42] >> 8 & 1) && (sf == 4 || sf == 5 || (df >= 2 && df <= 5));
            cnt.two_alphas += two;
            dual = two && has_dual;
            const VkBlendFactor da = has_alpha ? VK_BLEND_FACTOR_DST_ALPHA : VK_BLEND_FACTOR_ONE, ida = has_alpha ? VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA : VK_BLEND_FACTOR_ZERO;
            const VkBlendFactor sa = dual ? VK_BLEND_FACTOR_SRC1_ALPHA : VK_BLEND_FACTOR_SRC_ALPHA, isa = dual ? VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            const VkBlendFactor src[8] = {VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, sa, isa, da, ida};
            const VkBlendFactor dst[8] = {VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, dual ? VK_BLEND_FACTOR_SRC1_COLOR : VK_BLEND_FACTOR_SRC_COLOR,
                                          dual ? VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR : VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, sa, isa, da, ida};
            key.mode = 1; key.sf = (uint8_t)src[sf]; key.df = (uint8_t)dst[df];
        }
    } else if (cm >> 1 & 1) {
        const uint32_t op = cm >> 12 & 15;
        if (op == 3) {}                                  // a plain copy
        else if (has_logic) { key.mode = 3; key.op = (uint8_t)op; }                  // GX counts them as Vulkan does
        else ++cnt.no_logic;
    }
    const uint32_t bp42 = bp[0x42];
    const bool give_up = !has_dual && key.mode == 1 && (bp42 >> 8 & 1) && ((cm >> 8 & 7) == 4 || (cm >> 8 & 7) == 5 || (cm >> 5 & 7) == 4 || (cm >> 5 & 7) == 5);
    if (give_up) { bp[0x42] &= ~0x100u; prog_dirty = true; }                         // as video.cpp: blended right, the written alpha the blend's
    key.prog = program_for(vflags & (uint8_t)~VTX_SMALL);
    if (give_up) { bp[0x42] = bp42; prog_dirty = true; }
    const VkPipeline pipe = pipe_for(key, dual);

    // ---- its data
    ++cnt.draws;
    VkCommandBuffer cb = s->cb;
    size_t at = where;
    Buf& vb = there ? placed : s->data.room((size_t)n * vsz, vsz, at);
    cnt.vertices += n;
    cnt.vertex_bytes += (size_t)n * vsz;
    const uint32_t base = (uint32_t)(at / vsz);
    if (!there) for (uint8_t* to = vb.p + at; uint32_t k : counts) { std::memcpy(to, pieces + 4, (size_t)k * vsz); to += (size_t)k * vsz; pieces += 4 + (size_t)k * vsz; }
    uniforms();
    const VkDescriptorSet tex = textures();

    // ---- what changed since the last draw
    if (pipe != now.pipe) { vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe); now.pipe = pipe; }
    if (uni_set != now.uni || uni_at[0] != now.at[0] || uni_at[1] != now.at[1] || tex != now.tex) {
        const VkDescriptorSet d[2] = {uni_set, tex};
        const bool only_uni = tex == now.tex, only_tex = uni_set == now.uni && uni_at[0] == now.at[0] && uni_at[1] == now.at[1];
        if (only_tex) vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, draw_pl, 1, 1, &tex, 0, nullptr);
        else vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, draw_pl, 0, only_uni ? 1 : 2, d, 2, uni_at);
        now.uni = uni_set; now.at[0] = uni_at[0]; now.at[1] = uni_at[1]; now.tex = tex;
    }
    if (vb.b != now.vtx) {
        const VkBuffer b[2] = {vb.b, zeros.b};
        const VkDeviceSize o[2] = {0, 0};
        vkCmdBindVertexBuffers(cb, 0, 2, b, o);
        now.vtx = vb.b;
    }
    if (std::memcmp(&view, &now.view, sizeof view)) { vkCmdSetViewport(cb, 0, 1, &view); now.view = view; }
    if (std::memcmp(&cut, &now.cut, sizeof cut)) { vkCmdSetScissor(cb, 0, 1, &cut); now.cut = cut; }
    auto set = [&](int& was, int v, auto f) { if (was != v) { f(cb, v); was = v; } };
    set(now.cull, tri && cull ? (cull == 1 ? (int)VK_CULL_MODE_BACK_BIT : (int)VK_CULL_MODE_FRONT_BIT) : 0, [](VkCommandBuffer c, int v) { vkCmdSetCullMode(c, (VkCullModeFlags)v); });
    set(now.ztest, (int)(zm & 1), [](VkCommandBuffer c, int v) { vkCmdSetDepthTestEnable(c, (VkBool32)v); });
    set(now.zwrite, (int)(zm >> 4 & 1), [](VkCommandBuffer c, int v) { vkCmdSetDepthWriteEnable(c, (VkBool32)v); });
    set(now.zfunc, (int)(zm >> 1 & 7), [](VkCommandBuffer c, int v) { vkCmdSetDepthCompareOp(c, (VkCompareOp)v); });
    auto topo = [&](VkPrimitiveTopology t, bool restart) {
        set(now.topo, (int)t, [](VkCommandBuffer c, int v) { vkCmdSetPrimitiveTopology(c, (VkPrimitiveTopology)v); });
        set(now.restart, (int)restart, [](VkCommandBuffer c, int v) { vkCmdSetPrimitiveRestartEnable(c, (VkBool32)v); });
    };
    auto indices = [&](VkBuffer b) { if (b != now.ix) { vkCmdBindIndexBuffer(cb, b, 0, VK_INDEX_TYPE_UINT16); now.ix = b; } };

    // ---- the call: the pieces lie one after another, so one is enough unless a list ends in the middle
    int each = 0;                                        // vertices a primitive, of a list
    VkPrimitiveTopology t;
    switch (prim) {
    case 0x80: case 0x88: each = 4; t = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; break;
    case 0x90: each = 3; t = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; break;
    case 0x98: t = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; break;
    case 0xA0: t = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN; break;
    case 0xA8: each = 2; t = VK_PRIMITIVE_TOPOLOGY_LINE_LIST; break;
    case 0xB0: t = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP; break;
    default: each = 1; t = VK_PRIMITIVE_TOPOLOGY_POINT_LIST; break;
    }
    for (size_t i = 0, first = base; i < counts.size();) {
        size_t e = i + 1;
        uint32_t total = counts[i];
        const uint32_t most = each == 4 ? 65536 : 65535;
        for (; e < counts.size() && total + counts[e] < most && (!each || total % (uint32_t)each == 0); ++e) total += counts[e];
        if (each == 4) {
            topo(t, false);
            indices(quad_ix.b);
            for (uint32_t done = 0; done < total / 4; done += 65536 / 4)
                vkCmdDrawIndexed(cb, std::min(total / 4 - done, 65536u / 4) * 6, 1, 0, (int32_t)(first + done * 4), 0);
        } else if (each || e == i + 1) {
            topo(t, false);
            if (total) vkCmdDraw(cb, total, 1, (uint32_t)first, 0);
        } else {
            topo(t, true);
            const std::vector<uint32_t> part(counts.begin() + (ptrdiff_t)i, counts.begin() + (ptrdiff_t)e);
            const Joined& j = joins.get(part, total);
            indices(joins.buf.b);
            vkCmdDrawIndexed(cb, j.count, 1, j.at, (int32_t)first, 0);
        }
        ++cnt.calls;
        first += total;
        i = e;
    }
}

Buf back;
void read_back(Img& t, VkGxPicture& p) {
    const size_t n = (size_t)t.w * t.h * 4;
    if (back.size < n) back = buf_make(n, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true);
    frame_open();
    pass_end();
    VkImageMemoryBarrier2 b = barrier(t, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    barriers(s->cb, &b, 1);
    VkBufferImageCopy c{0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {(uint32_t)t.w, (uint32_t)t.h, 1}};
    vkCmdCopyImageToBuffer(s->cb, t.i, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, back.b, 1, &c);
    VkMemoryBarrier2 m{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, nullptr, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT};
    VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    d.memoryBarrierCount = 1;
    d.pMemoryBarriers = &m;
    vkCmdPipelineBarrier2(s->cb, &d);
    frame_send();
    VK(vkDeviceWaitIdle(dev));
    p.w = t.w; p.h = t.h;
    p.px.assign(back.p, back.p + n);
}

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

}  // namespace

void vkgx_open(const VkGxOptions& o) {
    opt = o;
    PFN_vkGetInstanceProcAddr get = nullptr;
#ifdef _WIN32
    if (HMODULE lib = LoadLibraryA(opt.driver.empty() ? "vulkan-1.dll" : opt.driver.c_str())) get = reinterpret_cast<PFN_vkGetInstanceProcAddr>(reinterpret_cast<void*>(GetProcAddress(lib, "vkGetInstanceProcAddr")));
#else
    if (void* lib = dlopen(opt.driver.empty() ? "libvulkan.so" : opt.driver.c_str(), RTLD_NOW)) {
        get = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib, "vkGetInstanceProcAddr"));
        // a driver file by itself (Turnip): under the loader's name for it
        if (!get) get = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib, "vk_icdGetInstanceProcAddr"));
        // Turnip as made for phones: only Android's own way in (hardware.h and hwvulkan.h, laid out here)
        struct Module; struct Device;
        struct Methods { int (*open)(const Module*, const char*, Device**); };
        struct Module { uint32_t tag; uint16_t api, hal; const char *id, *name, *author; Methods* methods; void* dso; };
        struct Device { uint32_t tag, version; Module* module; uint64_t reserved[12]; int (*close)(Device*);
                        void *extensions, *create; PFN_vkGetInstanceProcAddr get; };
        if (!get)
            if (auto* m = static_cast<Module*>(dlsym(lib, "HMI")); m && m->tag == 0x48574D54 && m->methods) {       // "HWMT"
                Device* d = nullptr;
                const int r = m->methods->open(m, "vk0", &d);
                if (!r && d) get = d->get; else say("the driver file does not open: %d", r);
            }
        if (!get) say("the driver file has no way in");
    } else say("%s", dlerror());
#endif
    if (!get) die("no Vulkan here");
    auto create = reinterpret_cast<PFN_vkCreateInstance>(get(nullptr, "vkCreateInstance"));
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "wiikit", 1, "wiikit", 1, VK_API_VERSION_1_3};
    VkInstanceCreateInfo ic{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ic.pApplicationInfo = &app;
    const char* layer = "VK_LAYER_KHRONOS_validation";
    const char* exts[] = {VK_EXT_DEBUG_UTILS_EXTENSION_NAME, VK_EXT_LAYER_SETTINGS_EXTENSION_NAME};
    const VkBool32 yes = VK_TRUE;
    VkLayerSettingEXT set{layer, "validate_sync", VK_LAYER_SETTING_TYPE_BOOL32_EXT, 1, &yes};
    VkLayerSettingsCreateInfoEXT sets{VK_STRUCTURE_TYPE_LAYER_SETTINGS_CREATE_INFO_EXT, nullptr, 1, &set};
    if (opt.debug) {
        ic.enabledLayerCount = 1; ic.ppEnabledLayerNames = &layer;
        ic.enabledExtensionCount = 2; ic.ppEnabledExtensionNames = exts;
        ic.pNext = &sets;
    }
    VK(create(&ic, nullptr, &inst));
#define LOAD(n) n = reinterpret_cast<PFN_##n>(get(inst, #n)); if (!n) die("no " #n);
    I_FUNCS(LOAD)
#undef LOAD
    if (opt.debug) {
        VkDebugUtilsMessengerCreateInfoEXT m{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
        m.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
        m.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
        m.pfnUserCallback = on_message;
        VkDebugUtilsMessengerEXT h;
        VK(reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(get(inst, "vkCreateDebugUtilsMessengerEXT"))(inst, &m, nullptr, &h));
    }
    uint32_t n = 16;
    VkPhysicalDevice all[16];
    if (VkResult r = vkEnumeratePhysicalDevices(inst, &n, all); r != VK_SUCCESS && r != VK_INCOMPLETE) die("no devices", r);
    int best = -1;
    VkPhysicalDeviceVulkan12Properties p12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
    VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &p12}, mine{};
    for (uint32_t i = 0; i < n; ++i) {
        vkGetPhysicalDeviceProperties2(all[i], &props);
        const auto& p = props.properties;
        say("device %u: %s, Vulkan %u.%u.%u, driver %s %s", i, p.deviceName, VK_API_VERSION_MAJOR(p.apiVersion), VK_API_VERSION_MINOR(p.apiVersion),
            VK_API_VERSION_PATCH(p.apiVersion), p12.driverName, p12.driverInfo);
        if (p.apiVersion < VK_API_VERSION_1_3 || (!opt.device.empty() && !std::strstr(p.deviceName, opt.device.c_str()))) continue;
        const int rank = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : 1;
        if (rank > best) { best = rank; phys = all[i]; mine = props; }
    }
    if (best < 0) die("no device with Vulkan 1.3");
    limits = mine.properties.limits;
    unified = mine.properties.deviceType != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    tick_ns = limits.timestampPeriod;
    uni_align = std::max<size_t>(16, limits.minUniformBufferOffsetAlignment);
    vkGetPhysicalDeviceMemoryProperties(phys, &mem_props);
    std::string kinds;
    for (uint32_t i = 0; i < mem_props.memoryTypeCount; ++i) kinds += " " + std::to_string(mem_props.memoryTypes[i].propertyFlags);
    say("memory kinds (1 the chip's, 2 seen by the processor, 4 coherent, 8 cached):%s", kinds.c_str());

    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f13};
    vkGetPhysicalDeviceFeatures2(phys, &f);
    if (!f13.dynamicRendering || !f13.synchronization2 || !f13.shaderDemoteToHelperInvocation) die("a part of Vulkan 1.3 is missing");
    has_dual = f.features.dualSrcBlend && !opt.no_dual;
    has_logic = f.features.logicOp;
    say("using %s: second blend colour %s, logic operations %s", mine.properties.deviceName, has_dual ? "yes" : "no", has_logic ? "yes" : "no");
    VkPhysicalDeviceVulkan13Features w13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    w13.dynamicRendering = w13.synchronization2 = w13.shaderDemoteToHelperInvocation = VK_TRUE;
    VkPhysicalDeviceFeatures2 want{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &w13};
    want.features.dualSrcBlend = has_dual;
    want.features.logicOp = has_logic;
    uint32_t nq = 8;
    VkQueueFamilyProperties qf[8];
    vkGetPhysicalDeviceQueueFamilyProperties(phys, &nq, qf);
    while (family < nq && !(qf[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++family;
    if (family == nq) die("no queue that draws");
    const float prio = 1;
    VkDeviceQueueCreateInfo qc{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, family, 1, &prio};
    VkDeviceCreateInfo dc{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &want};
    dc.queueCreateInfoCount = 1;
    dc.pQueueCreateInfos = &qc;
    VK(vkCreateDevice(phys, &dc, nullptr, &dev));
#define LOAD(n) n = reinterpret_cast<PFN_##n>(vkGetDeviceProcAddr(dev, #n)); if (!n) die("no " #n);
    D_FUNCS(LOAD)
#undef LOAD
    vkGetDeviceQueue(dev, family, 0, &queue);

    std::vector<uint8_t> kept;
    if (!opt.pipelines.empty())
        if (FILE* file = std::fopen(opt.pipelines.c_str(), "rb")) {
            uint8_t buf[65536];
            for (size_t k; (k = std::fread(buf, 1, sizeof buf, file)) > 0;) kept.insert(kept.end(), buf, buf + k);
            std::fclose(file);
        }
    VkPipelineCacheCreateInfo pc{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, nullptr, 0, kept.size(), kept.data()};
    if (vkCreatePipelineCache(dev, &pc, nullptr, &pipe_cache) != VK_SUCCESS) {      // another driver's: without it
        pc.initialDataSize = 0;
        VK(vkCreatePipelineCache(dev, &pc, nullptr, &pipe_cache));
    }

    uni_layout = set_layout(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 2, true);
    tex_layout = set_layout(VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8, false);
    copy_layout = set_layout(VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2, false);
    const VkDescriptorSetLayout both[2] = {uni_layout, tex_layout};
    VkPipelineLayoutCreateInfo lc{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    lc.setLayoutCount = 2;
    lc.pSetLayouts = both;
    VK(vkCreatePipelineLayout(dev, &lc, nullptr, &draw_pl));
    VkPushConstantRange range{VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32};
    lc.setLayoutCount = 1;
    lc.pSetLayouts = &copy_layout;
    lc.pushConstantRangeCount = 1;
    lc.pPushConstantRanges = &range;
    VK(vkCreatePipelineLayout(dev, &lc, nullptr, &copy_pl));
    fixed_pool = sets_pool(256, 64, 512);

    for (Slot& t : slots) {
        VkCommandPoolCreateInfo c{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, 0, family};
        VK(vkCreateCommandPool(dev, &c, nullptr, &t.pool));
        VkCommandBufferAllocateInfo a{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, t.pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 2};
        VkCommandBuffer cb[2];
        VK(vkAllocateCommandBuffers(dev, &a, cb));
        t.up = cb[0]; t.cb = cb[1];
        VkFenceCreateInfo fc{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VK(vkCreateFence(dev, &fc, nullptr, &t.fence));
        VkQueryPoolCreateInfo q{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        q.queryType = VK_QUERY_TYPE_TIMESTAMP;
        q.queryCount = 2;
        VK(vkCreateQueryPool(dev, &q, nullptr, &t.q));
    }
    quad_ix = buf_make(65536 / 4 * 6 * 2, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    auto* ix = reinterpret_cast<uint16_t*>(quad_ix.p);
    for (uint32_t k = 0; k < 65536 / 4; ++k) for (uint32_t d : {0u, 1u, 2u, 0u, 2u, 3u}) *ix++ = (uint16_t)(4 * k + d);
    zeros = buf_make(64, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    std::memset(zeros.p, 0, 64);
    const uint8_t black[4] = {0, 0, 0, 255};             // what OpenGL reads where no texture is
    upload(dummy, 1, 1, 1, black);
}

void vkgx_scale(int quarters) {
    if (efb_col.i) return;
    Q = quarters;
    constexpr VkImageUsageFlags use = VK_IMAGE_USAGE_SAMPLED_BIT;
    efb_col = img_make(px(EFB_W), px(EFB_H), 1, RGBA, use | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    efb_dep = img_make(px(EFB_W), px(EFB_H), 1, VK_FORMAT_D32_SFLOAT, use | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
    for (int d = 0; d < 2; ++d) {
        copy_set[d] = set_from(fixed_pool, copy_layout);
        const VkDescriptorImageInfo i[2] = {{sampler(0, 0), d ? dummy.v : efb_col.v, READ}, {sampler(0, 0), d ? efb_dep.v : dummy.v, READ}};
        VkWriteDescriptorSet w[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
        for (uint32_t k = 0; k < 2; ++k) { w[k].dstSet = copy_set[d]; w[k].dstBinding = k; w[k].descriptorCount = 1; w[k].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[k].pImageInfo = &i[k]; }
        vkUpdateDescriptorSets(dev, 2, w, 0, nullptr);
    }
    clear = Clear{true, true, {0, 0, efb_col.w, efb_col.h}};         // as the console starts: black, far
}

void vkgx_load(const VkGxState& t) {
    std::memcpy(bp, t.bp, sizeof bp);
    std::memcpy(xf, t.xf, sizeof xf);
    std::memcpy(tev_reg, t.reg, sizeof tev_reg);
    std::memcpy(tev_konst, t.konst, sizeof tev_konst);
    std::memcpy(map_src, t.src, sizeof map_src);
    xf_dirty = ps_dirty = prog_dirty = tex_dirty = true;
}
void vkgx_texture(uint32_t id, int w, int h, int levels, const uint8_t* p) { upload(texs[id], w, h, levels, p); }
void vkgx_copy(uint32_t addr, int w, int h, const uint8_t* p) {
    upload(efb_copies[addr], w, h, 1, p, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
}

uint8_t* vkgx_place(size_t bytes) { placed = buf_make(bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT); return placed.p; }

void vkgx_run(const uint8_t* p, size_t size, bool (*want)(), void (*picture)(const VkGxPicture&)) {
    const uint8_t* end = p + size;
    ahead_end = end;
    while (p < end) {
        ahead = p;
        switch (*p++) {
        case VC_BP: { const uint32_t v = rd<uint32_t>(p); ahead = p; bp_set(v); break; }
        case VC_XF: {
            const uint16_t a = rd<uint16_t>(p), n = rd<uint16_t>(p);
            if (std::memcmp(&xf[a], p, 4u * n)) {
                std::memcpy(&xf[a], p, 4u * n);
                xf_dirty = true;
                if (a + n > 0x1000) { prog_dirty = true; ps_dirty = true; }           // the fog's range asks for the viewport
            }
            p += 4u * n;
            break;
        }
        case VC_DRAW: {
            const uint8_t prim = rd<uint8_t>(p), fl = rd<uint8_t>(p);
            const uint32_t pieces = rd<uint32_t>(p);
            draw(prim, fl, p, pieces);
            if (fl & VTX_PLACED) p += 4 + 4 * (size_t)pieces;
            else for (uint32_t i = 0; i < pieces; ++i) { const uint32_t n = rd<uint32_t>(p); p += (size_t)n * (fl & VTX_SMALL ? sizeof(SVtx) : sizeof(GVtx)); }
            break;
        }
        case VC_TEXUP: {
            const uint8_t m = rd<uint8_t>(p);
            const uint32_t id = rd<uint32_t>(p);
            const int w = rd<uint16_t>(p), h = rd<uint16_t>(p), levels = rd<uint8_t>(p);
            upload(texs[id], w, h, levels, p);
            for (int l = 0; l < levels; ++l) p += (size_t)std::max(1, w >> l) * std::max(1, h >> l) * 4;
            map_src[m] = id;
            break;
        }
        case VC_TEXBIND: { const uint8_t m = rd<uint8_t>(p); map_src[m] = rd<uint32_t>(p); tex_dirty = true; break; }
        case VC_TEXEFB: { const uint8_t m = rd<uint8_t>(p); map_src[m] = 1ull << 32 | rd<uint32_t>(p); tex_dirty = true; break; }
        case VC_TEXDROP: {
            auto it = texs.find(rd<uint32_t>(p));
            if (it != texs.end()) { frame_open(); drop_later(it->second); texs.erase(it); tex_dirty = true; }
            break;
        }
        case VC_FRAME:
            ++cnt.frames;
            if (want()) {
                static VkGxPicture pic;
                read_back(xfbs[last_xfb], pic);
                picture(pic);
            } else frame_send();
            break;
        case VC_DRAWDONE: break;
        default: die("a record with an unknown byte", p[-1]);
        }
    }
}

void vkgx_finish() {
    if (open_) frame_send();
    VK(vkDeviceWaitIdle(dev));
}
VkGxStats vkgx_stats(bool reset) { VkGxStats t = cnt; if (reset) cnt = {}; return t; }
uint64_t vkgx_errors() { return faults; }
void vkgx_close() {
    if (opt.pipelines.empty()) return;
    size_t n = 0;
    if (vkGetPipelineCacheData(dev, pipe_cache, &n, nullptr) != VK_SUCCESS || !n) return;
    std::vector<uint8_t> d(n);
    if (vkGetPipelineCacheData(dev, pipe_cache, &n, d.data()) != VK_SUCCESS) return;
    if (FILE* f = std::fopen(opt.pipelines.c_str(), "wb")) { std::fwrite(d.data(), 1, n, f); std::fclose(f); }
}
