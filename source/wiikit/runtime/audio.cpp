// wiikit runtime — the host's audio: what the AI DMA plays goes to an SDL3
// audio stream.
//
// The AI's pace comes from the clock thread (hw.cpp: one block per period of
// host time), the device's from its own crystal; the two drift apart slowly,
// and the guest can be late with a frame. The stream starts, and restarts
// after running dry, only with kTarget of sound queued, a cushion against
// that jitter; after that the stream's playback speed is nudged to hold the
// queue at kTarget: at most 0.5% near it (the clocks drift by far less, and
// more is heard as pitch), up to 2% when a stall has left it 10 ms away. What is heard stays about
// kTarget behind what the game counts: that matters for the rhythm game,
// whose beats come from the audio clock. Past kMaxQueue a block is dropped.
//
// WIIKIT_AUDIODBG=1 reports the queue and the speed every few seconds.
//
// WIIKIT_MUTE=1: nothing is heard, everything else runs as with sound.
//
// The device is opened by a thread of its own: Android's sound service can be
// locked up for minutes, and the open call then does not come back. The game
// starts without sound and the sound joins in, softly, once there is a device;
// one that cannot be opened is tried again. For tests: WIIKIT_SOUNDLATE=seconds
// stands for a locked up service, WIIKIT_SOUNDFAIL=n lets the first n tries fail.
//
// The device's own rate and buffer. SDL opens it at 44100 when asked for less, and a device whose mixer runs at 48000
// then fetches 20 ms at a time: more than SDL's small buffers hold, the rest of each fetch stays silent and the queue
// here overflows (Retroid Pocket 6, 29 Dec 2026: 13 % of the sound was lost, 50 gaps a second). So it is opened at 48000;
// and where blocks still go lost second after second, it is closed and opened again with buffers four times as large.
// For tests: WIIKIT_SOUNDRATE=44100, WIIKIT_SOUNDFRAMES=n (what is asked for at first), WIIKIT_SOUNDHEAL=0 (never again).
//
// WIIKIT_AUDIODUMP=file.wav writes everything played, for checking the mix
// without ears.
#include "rt.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr double kTarget = 0.02, kMaxQueue = 0.1;   // seconds
std::atomic<SDL_AudioStream*> stream{nullptr};       // set once, by open_device; paused until kTarget is queued
bool dbg = std::getenv("WIIKIT_AUDIODBG") != nullptr;
double smoothed = 0;                                 // queued seconds, low-passed
bool playing = false;
uint64_t underruns = 0;
uint32_t stream_rate = 32000;
uint64_t dropped = 0;
int device_frames = 256;                            // what the device's buffer is asked to be
uint32_t blocks = 0, lost = 0, bad = 0;              // since the last look: blocks played, blocks dropped; looks in a row with too many
bool heard = false, missed = false;                  // a device that comes while the game is sounding: from silence
FILE* dump = nullptr;
uint32_t dump_rate = 0, dump_bytes = 0;
int16_t last[2] = {0, 0};                          // the last sample played, left and right
constexpr uint32_t kSoft = 320;                    // samples: 10 ms
uint32_t risen = kSoft;                            // audio_break: how far what came after it has risen (blocks are 3 ms)

void wav_header(FILE* f, uint32_t rate, uint32_t bytes) {
    auto u32 = [&](uint32_t v) { uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)}; std::fwrite(b, 1, 4, f); };
    auto u16 = [&](uint16_t v) { uint8_t b[2] = {(uint8_t)v, (uint8_t)(v >> 8)}; std::fwrite(b, 1, 2, f); };
    std::fseek(f, 0, SEEK_SET);
    std::fwrite("RIFF", 1, 4, f); u32(36 + bytes); std::fwrite("WAVEfmt ", 1, 8, f);
    u32(16); u16(1); u16(2); u32(rate); u32(rate * 4); u16(4); u16(16);
    std::fwrite("data", 1, 4, f); u32(bytes);
    std::fseek(f, 0, SEEK_END);
}

void close_dump() {
    if (!dump) return;
    wav_header(dump, dump_rate, dump_bytes);
    std::fclose(dump);
    dump = nullptr;
}

void open_device() {
    using namespace std::chrono;
    const char* late = std::getenv("WIIKIT_SOUNDLATE");
    const char* fail = std::getenv("WIIKIT_SOUNDFAIL");
    const char* mute = std::getenv("WIIKIT_MUTE");
    const char* want = std::getenv("WIIKIT_SOUNDRATE");
    const int rate = want && std::atoi(want) >= 8000 ? std::atoi(want) : 48000;
    const auto begin = steady_clock::now();
    if (late) std::this_thread::sleep_for(duration<double>(std::atof(late)));
    for (int n = 1, failing = fail ? std::atoi(fail) : 0;; ++n) {
        SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, std::to_string(device_frames).c_str());
        SDL_AudioSpec spec = {SDL_AUDIO_S16, 2, rate};
        SDL_AudioStream* s = n <= failing ? nullptr : SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
        if (s) {
            if (mute && *mute == '1') { SDL_SetAudioStreamGain(s, 0.0f); rt_log("audio: muted"); }
            SDL_AudioSpec real = {}; int frames = 0;
            SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(s), &real, &frames);
            spec.freq = 32000;                       // what the game gives, until it says otherwise
            SDL_SetAudioStreamFormat(s, &spec, nullptr);
            stream_rate = 32000;
            const char* name = SDL_GetAudioDeviceName(SDL_GetAudioStreamDevice(s));
            rt_log("audio: %s, open after %.2f s, try %d", name ? name : "a device", duration<double>(steady_clock::now() - begin).count(), n);
            rt_log("audio: the device plays %d a second, %d at a time", real.freq, frames);
            stream.store(s, std::memory_order_release);
            return;
        }
        if (n == 1) rt_log("audio: no device: %s; trying again", n <= failing ? "a test wants it so" : SDL_GetError());
        std::this_thread::sleep_for(seconds(n < 15 ? 2 : 10));
    }
}

// Too many blocks lost, look after look: the device's buffers are too small for what it fetches at once. The hardware lock is held.
void look() {
    static const bool heal = [] { const char* p = std::getenv("WIIKIT_SOUNDHEAL"); return !p || *p != '0'; }();
    if (++blocks < 600) return;                      // about 2 s
    bad = lost > 20 ? bad + 1 : 0;
    blocks = lost = 0;
    if (bad < 2 || !heal || device_frames >= 4096) return;
    bad = 0;
    device_frames *= 4;
    rt_log("audio: the device loses sound; opened again with a buffer of %d", device_frames);
    SDL_AudioStream* old = stream.exchange(nullptr, std::memory_order_acq_rel);
    playing = heard = false, missed = true;
    std::thread([old] { std::this_thread::sleep_for(std::chrono::milliseconds(300)); SDL_DestroyAudioStream(old); open_device(); }).detach();
}

}  // namespace

void audio_init(bool enabled) {
    if (const char* p = std::getenv("WIIKIT_AUDIODUMP")) {
        dump = std::fopen(p, "wb");
        if (dump) { wav_header(dump, 32000, 0); std::atexit(close_dump); }
    }
    if (!enabled) return;
    if (const char* p = std::getenv("WIIKIT_SOUNDFRAMES")) device_frames = std::clamp(std::atoi(p), 64, 8192);   // 256: about 5 ms
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) { rt_log("audio: %s", SDL_GetError()); return; }
    std::thread(open_device).detach();
}

void audio_pause(bool on) {
    if (!stream) return;
    if (on) SDL_PauseAudioStreamDevice(stream);
    else if (playing) SDL_ResumeAudioStreamDevice(stream);   // else audio_play starts it, with its cushion
}

static uint32_t last_rate = 0;
static void put(std::vector<int16_t>& lr, uint32_t frames, uint32_t rate);
void audio_play(const uint8_t* be_rl, uint32_t frames, uint32_t rate) {
    if (!frames) return;
    if (stream && !heard) { heard = true; if (missed) risen = 0; }
    else if (!stream) missed = true;
    if (!stream && !dump) return;
    static std::vector<int16_t> lr;
    lr.resize(2 * (size_t)frames);
    for (uint32_t i = 0; i < frames; ++i) {
        const uint8_t* p = be_rl + 4 * i;
        lr[2 * i + 1] = (int16_t)(p[0] << 8 | p[1]);  // right
        lr[2 * i] = (int16_t)(p[2] << 8 | p[3]);      // left
    }
    for (uint32_t i = 0; i < frames && risen < kSoft; ++i, ++risen) for (int k = 0; k < 2; ++k) lr[2 * i + k] = (int16_t)(lr[2 * i + k] * (int)risen / (int)kSoft);
    last[0] = lr[2 * frames - 2], last[1] = lr[2 * frames - 1];
    put(lr, frames, rate);
}

// The game is about to stand still, or goes on from another moment (snap.cpp): the sound ends within 10 ms and
// begins again as softly, in place of a click. The hardware lock is held, as for audio_play.
void audio_break() {
    if (!last_rate || !risen) return;
    std::vector<int16_t> lr(2 * kSoft);
    for (uint32_t i = 0; i < kSoft; ++i) for (int k = 0; k < 2; ++k) lr[2 * i + k] = (int16_t)(last[k] * (int)(kSoft - 1 - i) / (int)kSoft);
    last[0] = last[1] = 0;
    risen = 0;
    put(lr, kSoft, last_rate);
}

static void put(std::vector<int16_t>& lr, uint32_t frames, uint32_t rate) {
    last_rate = rate;
    if (dump) {
        if (!dump_rate) {
            dump_rate = rate;
            rt_log("audio: the file begins at %.3f s", (double)SDL_GetTicksNS() / 1e9);
        }
        std::fwrite(lr.data(), 2, lr.size(), dump);  // little-endian hosts
        uint32_t before = dump_bytes;
        dump_bytes += (uint32_t)(lr.size() * 2);
        if (dump_bytes / (dump_rate * 4) != before / (dump_rate * 4)) {  // each second: the runtime
            wav_header(dump, dump_rate, dump_bytes);                     // quits with _Exit, no atexit
            std::fflush(dump);
        }
    }
    if (!stream) return;
    if (rate != stream_rate) {
        SDL_AudioSpec spec = {SDL_AUDIO_S16, 2, (int)rate};
        SDL_SetAudioStreamFormat(stream, &spec, nullptr);
        stream_rate = rate;
    }
    int queued = SDL_GetAudioStreamQueued(stream);
    if (playing && queued == 0) {                    // ran dry: wait for the cushion again
        SDL_PauseAudioStreamDevice(stream);
        playing = false;
        if (++underruns % 20 == 1) rt_log("audio: %llu underruns", (unsigned long long)underruns);
    }
    if (queued > (int)(kMaxQueue * rate * 4)) {
        if (++dropped % 100 == 1) rt_log("audio: %llu blocks dropped (the device is behind)", (unsigned long long)dropped);
        ++lost;
        look();
        return;
    }
    look();
    if (!stream) return;
    SDL_PutAudioStreamData(stream, lr.data(), (int)(lr.size() * 2));
    double q = (double)queued / (rate * 4.0);
    if (!playing) {
        if (q + (double)frames / rate >= kTarget) {
            SDL_ResumeAudioStreamDevice(stream);
            playing = true;
            smoothed = kTarget;
        }
        return;
    }
    // hold the queue at kTarget: play faster when it grows, slower when it shrinks
    smoothed += (q - smoothed) * 0.01;
    double off = smoothed - kTarget, limit = std::fabs(off) > 0.01 ? 0.02 : 0.005;
    float ratio = (float)std::clamp(1.0 + off * 0.25, 1.0 - limit, 1.0 + limit);
    SDL_SetAudioStreamFrequencyRatio(stream, ratio);
    static uint64_t n = 0;
    if (dbg && ++n % 1000 == 0) rt_log("audio: queue %.1f ms (smoothed %.1f), speed %.4f", q * 1000, smoothed * 1000, ratio);
}
