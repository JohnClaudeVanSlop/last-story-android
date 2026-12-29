// Buttons that come as they change, for one who looks only now and then (video.cpp: the touch controller, the game once a frame).
// Each look shows at most one change of each button: a tap shorter than the time between two looks is still a press, and two are two.
// What nobody looked at for `late` is not made up for: after a loading screen or a pause it is as it is now.
#pragma once
#include <cstdint>
#include <cstring>

struct Taps {
    uint32_t now = 0, shown = 0;
    uint8_t due[32] = {};
    double looked = -1e9;
    static constexpr double late = 0.5;

    void change(uint32_t held) {
        for (uint32_t d = held ^ now; d; d &= d - 1) {
            uint8_t& n = due[__builtin_ctz(d)];
            n = n < 6 ? n + 1 : n - 1;                 // (three presses at most wait)
        }
        now = held;
    }
    void clear() { now = shown = 0; std::memset(due, 0, sizeof due); }
    uint32_t look(double seconds) {
        if (seconds - looked > late) { std::memset(due, 0, sizeof due); shown = now; }
        looked = seconds;
        for (int b = 0; b < 32; ++b) if (due[b]) { --due[b]; shown ^= 1u << b; }
        return shown;
    }
};
