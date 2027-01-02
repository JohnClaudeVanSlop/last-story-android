// The Last Story: parts of the game's display for a second screen below the first (the option "bottom-screen"; BOTTOM_SCREEN.md, step 1).
// Every flat thing of a picture is queued (fn_800BDB58) and drawn later by its class's own function. The first tells what it belongs
// to: the panel being made, by its layout's number, or the code that asks for it. The second puts the renderer's mark (video.h) around the
// thing's commands. With no second screen nothing is marked. Read only: nothing of the game's memory is written.
#include "rt.h"
#include "video.h"
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <unordered_map>

namespace {
enum { TOP = 0, PARTY = 1, MAP = 2, LARGE_MAP = 6, SMALL_GROUND = 10, PROMPT = 16 };        // + 4, + 8, 16: video.h
bool in_ram(uint32_t a) { return (a >= 0x80000000u && a < 0x817FFF00u) || (a >= 0x90000000u && a < 0x93FFFF00u); }
std::unordered_map<uint32_t, uint8_t> part_of;         // queued things that go below; the queue and the drawing are the same thread's
std::mutex mx;
const bool tell = std::getenv("TLS_BELOWLOG") != nullptr;  // every panel met, once, and who made it

bool hint = false;                                      // the friends' layout, used for BACK and SKIP in the command view: another caller; what is shot next, or (not this caller) a line that is spoken
int which(PPCContext& c, uint32_t& layout) {
    uint32_t panel = 0; layout = 0;
    if (const uint32_t o = ld32(c.r[13] - 0x6588); in_ram(o)) panel = ld32(o + 0x1A8);
    if (in_ram(panel)) if (const uint32_t l = ld32(panel + 0xDC); in_ram(l)) layout = ld32(l + 4);
    uint32_t from[12] = {c.lr};
    int n = 1;
    for (uint32_t sp = ld32(c.r[1]); n < 12 && in_ram(sp); sp = ld32(sp)) from[n++] = ld32(sp + 4);
    if (tell) {
        static std::map<std::pair<uint32_t, uint32_t>, int> met;
        uint32_t who = 0;
        for (int i = 0; i < n && !who; ++i) if (from[i] < 0x8005D000u || from[i] >= 0x80068000u) who = from[i];
        uint32_t sum = who; for (int i = 0; i < n; ++i) sum = sum * 31 + from[i];
        if (!met[{layout, layout ? sum ^ panel : who}]++) rt_log("below: panel %08X %08X layout %08X, class %08X, from %08X %08X %08X %08X %08X %08X %08X %08X", panel, in_ram(panel) ? ld32(panel) : 0, layout, in_ram(c.r[4]) && in_ram(ld32(c.r[4])) ? ld32(ld32(c.r[4]) + 0x10) : 0,
                                                       from[0], from[1], from[2], from[3], from[4], from[5], from[6], from[7]);
    }
    if (tell && layout == 0xEFA9133E) {                // the friends' panel, once: how many has the display?
        static bool done = false;
        if (!done) {
            done = true;
            for (int i = -12; i < 28; ++i) {           // its neighbours, one panel each
                const uint32_t p = panel + (uint32_t)(i * 0x3C0);
                if (!in_ram(p) || ld32(p) != ld32(panel)) continue;
                const uint32_t l = ld32(p + 0xDC);
                rt_log("below: row %d: panel %08X layout %08X", i, p, in_ram(l) ? ld32(l + 4) : 0);
            }
        }
    }
    hint = false; if (layout == 0xEFA9133E || layout == 0xCE050087) for (int i = 0; i < n; ++i) hint |= from[i] == 0x801F45C0u;
    switch (layout) {
    case 0xA49687B1: case 0xB792F16D: case 0xEFA9133E: case 0xB9F0F45B: case 0x3DB0D2E2: return PARTY;     // himself, his lives, the friends, theirs, what they cast
    case 0x00C60E8A: case 0x2EB4A43E: return PROMPT;       // "SEEK" and its cross; the hints with a button: seek, and what A does now
    default: break;
    }
    static uint64_t large_at = 0;                      // the large map's arrow is the pointer that menus use, too
    if (layout == 0x71D35A13 && from[4] == 0x800D2D30u && os_tb_now() - large_at < 6075000) return LARGE_MAP;
    if (from[0] == 0x804A9D9Cu || from[0] == 0x804A9DBCu) return SMALL_GROUND;
    bool map = false;
    for (int i = 0; i < n; ++i) { if (from[i] == 0x804A8E64u) { large_at = os_tb_now(); return LARGE_MAP; } map |= from[i] >= 0x804A8000u && from[i] < 0x804AD000u; }
    if (map) return MAP;
    return TOP;
}
// WIIKIT_WIDE: what stands at a side of the 16:9 picture goes to the side of the wider one: the party left, the boss's name and bar and the small map right
int edge(int p, uint32_t layout) {
    static const bool off = std::getenv("WIIKIT_WIDEEDGE") && *std::getenv("WIIKIT_WIDEEDGE") == '0';
    if (off) return 0;
    static const char* tried = std::getenv("TLS_WIDETRY");      // tests: this layout to the left
    if (tried && layout == std::strtoul(tried, nullptr, 16)) return VIDEO_EDGE_LEFT;
    if (p == PARTY) return hint ? 0 : VIDEO_EDGE_LEFT;
    if (layout == 0x1E815E8F) return VIDEO_EDGE_LEFT;      // the splinters of what a friend was casting when it is broken off: they fly from the bar
    if (layout == 0xCE050087) return hint ? VIDEO_EDGE_LEFT : 0;      // what is shot or cast next, on a band that comes in from the left edge; the subtitles have the same layout
    if (p == SMALL_GROUND) return VIDEO_EDGE_RIGHT | VIDEO_EDGE_APART;
    return p == MAP || layout == 0x3971CF55 || layout == 0x919A1CD5 ? VIDEO_EDGE_RIGHT : 0;
}
PPCFunc o_queue;
void queue(PPCContext& c) {
    const bool wide = video_wide() > 0, on = video_below() || video_touched() || wide;
    if (on || !part_of.empty()) {
        std::lock_guard<std::mutex> lk(mx);
        uint32_t layout = 0;
        int p = on ? which(c, layout) : TOP;
        const int side = wide ? edge(p, layout) : 0;
        if (p == PROMPT ? !video_touched() : !video_below()) p = TOP;
        p |= side;
        if (p) part_of[c.r[4]] = (uint8_t)p; else part_of.erase(c.r[4]);
    }
    o_queue(c);
}
void mark(uint32_t part) {                             // a BP register's load, as the game itself writes one
    ppc_mmio_write(0xCC008000u, 0x61, 1);
    ppc_mmio_write(0xCC008000u, VIDEO_BELOW_MARK << 24 | part, 4);
}
constexpr const char* DRAWS[] = {"fn_80065B34", "fn_800656C8", "fn_80067480", "fn_80065060", "fn_8006533C", "fn_8024372C", "fn_804AC418"};      // the last: the map's ground
constexpr int NDRAWS = sizeof DRAWS / sizeof *DRAWS;
PPCFunc o_draw[NDRAWS];
template <int K> void draw(PPCContext& c) {
    int p = TOP;
    if (!part_of.empty()) {
        std::lock_guard<std::mutex> lk(mx);
        if (auto i = part_of.find(c.r[3]); i != part_of.end()) p = i->second;
    }
    if (p) mark((uint32_t)p);
    o_draw[K](c);
    if (p) mark(0);
}
template <int K> void hook_draws() {
    if constexpr (K < NDRAWS) { o_draw[K] = ppc_hook(DRAWS[K], draw<K>); if (!o_draw[K]) rt_log("below: no function %s", DRAWS[K]); hook_draws<K + 1>(); }
}
void install() {
    o_queue = ppc_hook("fn_800BDB58", queue);
    hook_draws<0>();
}
RtGameLayer layer("bottom screen", install);
}  // namespace
