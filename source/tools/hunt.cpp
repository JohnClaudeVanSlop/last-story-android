// The Last Story, tests on the PC only: a player that looks for a fight. It is not in the app.
//   TLS_HUNT=1        in play the leader goes to the nearest living enemy and stays at it (the game strikes by itself when the
//                     stick points at one); with no enemy it walks about. The party's health is kept full.
//   TLS_HUNT=2        the same, and never put beside an enemy when the way is not found (else after 12 s of no progress)
//   TLS_WEAR=60       every enemy's health sinks from full to 2 % within so many seconds of the game near the leader: the later parts of a fight begin
//   TLS_MIX=1         in a fight also guard, roll, crossbow, abilities, all by chance (the number is the seed)
// What the game knows (seen in quick saves, port/tools/snapram): every figure is a task with "XTASKTAG" at +8, its class by the
// vtable at +0 (PlayerTask, EnemyTask, NpcTask, EmNNN.. for single kinds), where it stands at +528, what it does at +55C, its health
// (a float) at +7D8 and the most at +880.
#include "spots.h"
#include "rt.h"
#include "video.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef TLS_TRUE60
extern uint32_t g_t60_tick;
#endif
namespace {
const int how = std::getenv("TLS_HUNT") ? std::atoi(std::getenv("TLS_HUNT")) : 0;
const int wear = std::getenv("TLS_WEAR") ? std::atoi(std::getenv("TLS_WEAR")) : 0;
const uint32_t mix = std::getenv("TLS_MIX") ? (uint32_t)std::atoi(std::getenv("TLS_MIX")) : 0;
enum Kind { NOTHING, PLAYER, ENEMY, OTHER };
float num(uint32_t a) { uint32_t v = ld32(a); float x; std::memcpy(&x, &v, 4); return x; }
void put(uint32_t a, float x) { uint32_t v; std::memcpy(&v, &x, 4); st32(a, v); }
bool rom(uint32_t a) { return a >= 0x80700000u && a < 0x808A0000u && !(a & 3); }
Kind kind_of(uint32_t vt) {
    static std::unordered_map<uint32_t, Kind> known;
    if (auto it = known.find(vt); it != known.end()) return it->second;
    Kind k = NOTHING;
    if (rom(vt) && rom(ld32(vt))) {
        const uint32_t n = ld32(ld32(vt));
        std::string s;
        for (uint32_t i = 0; n >= 0x80700000u && n < 0x808A0000u && i < 60 && ld8(n + i); ++i) s += (char)ld8(n + i);
        k = s == "PlayerTask" ? PLAYER : s == "EnemyTask" || (s.size() > 4 && s[0] == 'E' && s[1] == 'm' && s[2] >= '0' && s[2] <= '9') ? ENEMY : OTHER;
        if (k == PLAYER || k == ENEMY) rt_log("hunt: %08X is %s", vt, s.c_str());
    }
    return known[vt] = k;
}
struct Who { uint32_t at; Kind kind; };
std::vector<Who> figures;
void look() {                                          // the figures lie at the top of the first memory
    figures.clear();
    for (uint32_t a = 0x81000000u; a < 0x817FE000u; a += 0x20)
        if (ld32(a + 8) == 0x58544153u && ld32(a + 12) == 0x4B544147u)
            if (Kind k = kind_of(ld32(a)); k == PLAYER || k == ENEMY) figures.push_back({a, k});
}
bool same(const Who& w) { return w.at && ld32(w.at + 8) == 0x58544153u && kind_of(ld32(w.at)) == w.kind; }

float sx = 0, sy = 0, vx = 0, vy = 0;                  // the sticks
bool active = false;
uint32_t press = 0;
void pad(ClassicState& k) {
    if (!active) return;
    k.lx = sx;
    k.ly = sy;
    if (vx || vy) { k.rx = vx; k.ry = vy; }
    k.buttons |= press;
}
constexpr float kPi = 3.14159265f;
float turn(float a) { while (a > kPi) a -= 2 * kPi; while (a < -kPi) a += 2 * kPi; return a; }

void step(bool cutscene) {
    static uint32_t n = 0, target = 0, since = 0, told = 0, fallen = 0, put_there = 0, hits = 0, walked = 0;
    static float ox = 0, oz = 0, yaw = 0, best = 1e9f, side = 0, full = 0, way = 0;
    static int puts = 0;                               // beside this one, without a blow since
    static bool have_yaw = false;
    static uint32_t out = 0, quiet = 0;
    static std::unordered_map<uint32_t, uint32_t> left;       // given up until this step
#ifdef TLS_TRUE60
    if (!g_t60_tick) return;                           // at 60 the hunter thinks at every second step: its waits last as long
#endif
    ++n;
    press = 0;
    static uint32_t scene = 0;
    vx = vy = 0;
    if (cutscene) {
        // a scene that waits for something (an aimed shot, a choice): after 25 s both sticks wander, and each button has its turn
        figures.clear(); target = 0; have_yaw = false;
        active = ++scene > 750;
        const float a = scene / 40.f;
        sx = vx = 0.5f * std::sin(a); sy = vy = 0.3f * std::sin(0.37f * a);
        static const uint32_t turns[] = {0x0004, 0x0010, 0x0200, 0x0080, 0x0020, 0x0004, 0x2000, 0x0008, 0x0040, 0x0004};     // ZR A R ZL Y ZR L X B ZR
        if (active && scene % 24 < 5) press = turns[scene / 24 % 10];
        if (mix && !active) { active = true; sx = sy = vx = vy = 0; if (scene % 90 < 3) press = 0x0010; }        // the script's A by steps, not by the clock: the same at 30 and at 60, however fast the PC is
        return;
    }
    scene = 0;
    if (n % 15 == 0 || figures.empty()) look();
    static uint32_t led = 0;                           // the one the player leads has 1 at +55C, the others' own minds 2 and more
    uint32_t me = 0, first = 0;
    for (const Who& w : figures) if (w.kind == PLAYER && same(w)) {
        if (!first) first = w.at;
        if (!me && ld32(w.at + 0x55C) == 1) me = w.at;
        const uint32_t most = ld32(w.at + 0x880);
        if (most && most < 100000 && num(w.at + 0x7D8) > 0) put(w.at + 0x7D8, (float)most);
    }
    // What every enemy loses, whoever strikes: "blows" counts each step in which the target's health fell, and one doing can take it away in
    // hundreds of small drops. A burst: the first drop of an enemy after 10 steps without one.
    static std::unordered_map<uint32_t, std::pair<float, uint32_t>> health;      // the last seen, and when it last fell
    static double lost = 0; static uint32_t bursts = 0, drops = 0, dead = 0;
    for (const Who& w : figures) if (w.kind == ENEMY && same(w)) {
        const float h = num(w.at + 0x7D8); auto [it, fresh] = health.try_emplace(w.at, h, 0u); auto& [was, when] = it->second;
        if (!fresh && h < was - 0.01f && was < 1e6f && h > -1e6f) { lost += was - std::max(h, 0.f); ++drops; if (!when || n - when > 10) ++bursts; when = n; if (was > 0 && h <= 0) ++dead; }
        was = h;
        if (wear) {                                    // full health and steps near the leader, by figure; a figure's place in memory can be used again: more health than before is a new one
            static std::unordered_map<uint32_t, std::pair<float, uint32_t>> begun;
            auto [b, first_seen] = begun.try_emplace(w.at, h, 0u);
            if (!first_seen && h > b->second.first + 0.5f) b->second = {h, 0};
            if (std::hypot(num(w.at + 0x528) - ox, num(w.at + 0x530) - oz) < 300) ++b->second.second;       // only while the leader is near: a fight has not begun before
            const float part = std::max(0.02f, 1.f - b->second.second / (30.f * wear)), most_now = b->second.first * part;
            if (h > most_now && h > 0 && h < 1e6f) { put(w.at + 0x7D8, most_now); was = most_now; if (w.at == target) full = std::min(full, most_now); }
        }
    }
    if (!me) me = same({led, PLAYER}) ? led : first;
    if (me && me != led) { led = me; have_yaw = false; ox = num(me + 0x528); oz = num(me + 0x530); }
    active = me != 0;
    if (!me) return;
    const float x = num(me + 0x528), z = num(me + 0x530), dx = x - ox, dz = z - oz, went = std::hypot(dx, dz);
    ox = x; oz = z;
    if (went < 20) way += went;
    // which way the camera looks: from what the stick did
    if (went > 0.15f && went < 5 && std::hypot(sx, sy) > 0.9f) {
        const float y = turn(std::atan2(dx, dz) - std::atan2(sx, sy));
        yaw = have_yaw ? turn(yaw + 0.25f * turn(y - yaw)) : y;
        have_yaw = true;
    }
    if (target && (!same({target, ENEMY}) || num(target + 0x7D8) <= 0)) {
        if (same({target, ENEMY})) { ++fallen; rt_log("hunt: %u has fallen, the %u.", target, fallen); }
        target = 0;
    }
    if (!target || n % 60 == 0) {
        uint32_t near = 0; float d = 1e9f; int living = 0;
        for (const Who& w : figures) if (w.kind == ENEMY && same(w) && num(w.at + 0x7D8) > 0) {
            ++living;
            if (auto it = left.find(w.at); it != left.end() && it->second > n) continue;
            const float ex = num(w.at + 0x528), ez = num(w.at + 0x530), e = std::hypot(ex - x, ez - z);
            if ((ex || ez) && e < d) d = e, near = w.at;
        }
        if (near && near != target) { target = near; since = n; best = d; full = num(near + 0x7D8); side = 0; puts = 0; }
        if (n - told >= 300) { told = n; rt_log("hunt: step %u, at %.0f %.0f, walked %.0f, %d living enemies, the nearest %.0f away, fallen %u, blows %u, put there %u; all enemies: lost %.0f in %u bursts (%u drops), dead %u", n, x, z, way, living, near ? d : -1.f, fallen, hits, put_there, lost, bursts, drops, dead); }
    }
    float want;
    if (target) {
        const float ex = num(target + 0x528), ez = num(target + 0x530), d = std::hypot(ex - x, ez - z), h = num(target + 0x7D8);
        if (h < full - 0.5f) { ++hits; full = h; since = n; puts = 0; }
        if (d < best - 3) { best = d; since = n; side = 0; }
        want = std::atan2(ex - x, ez - z);
        const uint32_t idle = n - since;
        if (idle > 60 && d > 12) side = ((idle / 45) % 4 == 0 ? 1.2f : (idle / 45) % 4 == 1 ? -1.2f : (idle / 45) % 4 == 2 ? 2.2f : -2.2f);
        if (idle > 360 && how != 2 && puts < 2 && !(mix && d > 400)) {       // the way is not found: beside it
            for (uint32_t o : {0x528u, 0x534u}) { put(me + o, ex + 6); put(me + o + 4, num(target + 0x52C) + 1); put(me + o + 8, ez + 6); }
            ++put_there; ++puts; since = n; best = 10; side = 0;
        } else if (idle > (puts ? 360u : 900u)) { left[target] = n + 1800; rt_log("hunt: %08X is left alone, %.0f away, health %.0f", target, d, h); target = 0; }
        want += side;
    } else {                                           // about: straight on, and another way at a wall
        static float dir = 0; static uint32_t slow = 0, stood = 0;
        slow = went < 0.1f ? slow + 1 : 0;
        if (slow > 20) { dir = turn(dir + 1.9f); slow = 0; }
        stood = went < 0.1f ? stood + 1 : 0;
        if (stood > 150) { out = n + 60; quiet = n + 450; stood = 0; }         // in a shop or a talk: B until out of it, no A for a while
        want = dir + 0.4f * std::sin(n / 90.f);
        if (!have_yaw) want = 0;
    }
    ++walked;
    if (n < out && !target) press = n % 12 < 4 ? 0x0040 : 0;
    const float s = have_yaw ? want - yaw : 0;
    sx = std::sin(s); sy = std::cos(s);
    if (n > quiet && n % (target ? 400 : 60) < 3) press = 0x0010;   // A: talks, doors, prompts (by a wall it hides: seldom in a fight)
    if (mix && target) {
        static uint32_t r = mix * 2654435761u | 1, what = 0, from = 0, until = 0, arrow = 0;
        const auto chance = [&] { r ^= r << 13; r ^= r >> 17; r ^= r << 5; return r; };
        if (n >= until) { what = chance() % 10; from = n; until = n + 45 + chance() % 45; static const uint32_t arrows[] = {1, 0x4000, 2, 0x8000}; arrow = arrows[chance() % 4]; }
        const uint32_t t = n - from;
        if (what == 0 && t < 30) press = 0x0200;                                                        // guard
        else if (what == 1 && t >= 8 && t < 11) press = 0x0040;                                         // roll, leap
        else if (what == 2 && t < 40) { press = 0x0080 | (t > 28 && t < 32 ? 0x0010 : 0); sx = sy = 0; }  // crossbow
        else if (what == 3) press = t < 3 ? 0x2000 : t >= 13 && t < 16 ? arrow : t >= 22 && t < 25 ? 0x0010 : 0;   // an ability
        else if (what == 4 && t < 4) press = 0x0020;
        else if (what == 5 && t < 4) press = 0x0004;
        else if (what == 6) press = t < 4 ? 0x0200 : t >= 8 && t < 11 ? 0x0010 : 0;
    }
}
struct Install { Install() { if (how) { spots_test_pad = pad; spots_test_step = step; } } } install;
}  // namespace

