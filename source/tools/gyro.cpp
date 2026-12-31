// The Last Story: aiming by moving the device (a gyroscope), only while the crosshair is there (the user, 30 Dec 2026).
//
// The two cameras of the aiming with the crosshair (fn_80384188, fn_80385B48) turn the view with one helper, fn_80383F7C, called twice a step:
// first around the room's vertical line, then up and down. Nothing else of the game calls it. It turns a place (r4) around another (r5), around an
// axis (r6), by the stick's speed. The device's way is added right after it, before the game holds the view at 70 degrees up and down and
// keeps it out of walls; so both stay as they are, and the stick too. Without the crosshair the helper is not called and nothing moves.
#include "rt.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <thread>

void gyro_turned(float left, float up);

namespace {
using Clock = std::chrono::steady_clock;
std::atomic<int64_t> g_left{0}, g_up{0};              // how far the device was turned and not yet used, in millionths of a radian
std::atomic<bool> g_any{false};                        // the device has said something at all: before that nothing here does anything
const bool tell = std::getenv("TLS_GYROLOG") != nullptr;
PPCFunc o_turn;
Clock::time_point g_last;                              // the last step with a crosshair

float at(uint32_t a) { return as_f32(ld32(a)); }

void add(uint32_t place, uint32_t around, uint32_t axis, double by) {
    double n[3], v[3];
    for (int i = 0; i < 3; i++) { n[i] = at(axis + 4 * i); v[i] = (double)at(place + 4 * i) - at(around + 4 * i); }
    const double l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (!(l > 1e-6)) return;
    for (double& x : n) x /= l;
    const double c = std::cos(by), s = std::sin(by), d = (n[0] * v[0] + n[1] * v[1] + n[2] * v[2]) * (1 - c);
    const double w[3] = {v[0] * c + (n[1] * v[2] - n[2] * v[1]) * s + n[0] * d, v[1] * c + (n[2] * v[0] - n[0] * v[2]) * s + n[1] * d,
                         v[2] * c + (n[0] * v[1] - n[1] * v[0]) * s + n[2] * d};
    for (int i = 0; i < 3; i++) if (!std::isfinite(w[i])) return;
    for (int i = 0; i < 3; i++) st32(place + 4 * i, as_u32((float)(w[i] + at(around + 4 * i))));
}

void turn(PPCContext& c) {
    const uint32_t from = c.lr, speed = c.r[3], place = c.r[4], around = c.r[5], axis = c.r[6];
    o_turn(c);
    if (!g_any.load(std::memory_order_relaxed)) return;
    const bool sideways = from == 0x803847E4u || from == 0x80386058u;
    if (!sideways && from != 0x80384808u && from != 0x8038607Cu) return;
    if (sideways) {
        const auto now = Clock::now();
        const bool fresh = now - g_last > std::chrono::milliseconds(250);        // the crosshair has only just come: what was turned before it does not count
        g_last = now;
        if (fresh) { g_left.exchange(0); g_up.exchange(0); }
    }
    const double by = (sideways ? -g_left.exchange(0) : g_up.exchange(0)) / 1e6;
    if (by == 0 || std::fabs(by) > 1.5) return;
    add(place, around, axis, by);
    if (tell) {
        static uint32_t n;
        if (n++ < 40 || n % 50 == 0) rt_log("gyro: %s %+.4f, the stick's own %+.4f", sideways ? "sideways" : "up", by, at(speed));
    }
}

void install() {
    o_turn = ppc_hook("fn_80383F7C", turn);
    if (!o_turn) return;
    // (tests without a device) TLS_GYRO=left:up, radians a second, said as a sensor says it: from outside, 200 times a second, crosshair or not
    float left = 0, up = 0;
    if (const char* e = std::getenv("TLS_GYRO"); e && std::sscanf(e, "%f:%f", &left, &up) == 2)
        std::thread([left, up] { for (;;) { std::this_thread::sleep_for(std::chrono::milliseconds(5)); ::gyro_turned(left / 200, up / 200); } }).detach();
}
RtGameLayer layer("gyroscope", install);
}  // namespace

// From the sensor's thread: the device was turned this far to the left and up since the last time, in radians.
void gyro_turned(float left, float up) {
    if (!std::isfinite(left) || !std::isfinite(up)) return;
    g_left.fetch_add((int64_t)std::lround(left * 1e6)); g_up.fetch_add((int64_t)std::lround(up * 1e6));
    g_any.store(true, std::memory_order_relaxed);
}
