// wiikit runtime — the slowdown recorder (slow.cpp), like a dashcam.
//
// WIIKIT_SLOW=FOLDER: the last lines of the log, the once-a-second figures, the presses and the device's clocks are
// kept in a ring, a file mapped into memory (FOLDER/ring.bin), so that a crash leaves it behind. When the game itself
// gets slow, the port is asked for a folder, a snapshot is taken there, and when the place is fast again the ring from
// 15 s before on goes there as record.txt, with some small pictures. WIIKIT_SLOWOFF=1: off at first (video_option
// "slowdown-recorder" switches it).
//
// ring.bin: "WKRING1\0", u32 state (1: the program runs, 0: it ended by itself), u32 0, u64 bytes written so far,
// u64 size of the ring, i64 seconds since 1970 at second 0 of the lines; from byte 64 on the ring.
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

struct SlowPort {
    std::string (*begin)(const std::string& why);      // a folder for a new recording, which exists; empty: none
    void (*end)(const std::string& dir, const std::string& facts);   // all is in it; facts: "name: value" lines
    void (*bad)();                                     // under 24 for five seconds
};
void slow_set_port(const SlowPort& port);              // all three are called on the recorder's own thread
void slow_enable(bool on);
extern std::atomic<bool> g_slow_on;

void slow_line(const char* s, size_t n);               // one line for the ring; any thread
void slow_note(const std::string& s);
// The port records by itself: the lines are kept whatever the setting, and the recorder begins nothing and asks nothing.
void slow_by_hand(bool on);
uint64_t slow_mark();                                  // here in the lines ...
std::string slow_since(uint64_t mark);                 // ... and all of them from there on
void slow_break(const char* why, double seconds);      // what comes now says nothing about speed, nor do the next seconds; a recording ends
void slow_place();                                     // the game goes to another place, or a cutscene begins or ends
void slow_rate(double frames);                         // the game's pace from now on, frames a second (30 until told): slow is under 29 of 30 of it
void slow_own();                                       // the port itself has just held the game up (a snapshot)
void slow_freeze();                                    // no frame for five seconds
void slow_closing();                   // the player quits: a recording under way ends (then slow_pictures_due's, then slow_closed)
void slow_closed();                                    // the program ends as it should
extern std::atomic<uint64_t> g_disc_bytes;             // read from the disc so far (disc.cpp)

// ---- the renderer's thread
void slow_frame();                                     // a frame of the game is drawn
void slow_second(double fps, double seconds);          // once a second
// Small pictures: what to do with the one shown now. slot -1: nothing; else it is copied there.
constexpr int SLOW_PICTURES = 40;
int slow_picture_slot();
// One to be read back now: its slot, or -1. The renderer hands its pixels over (RGBA, top row first).
int slow_picture_wanted();
// Before the pictures stop (a pause, the end): true while there are some to read at once; slot -1: ask again in a moment.
bool slow_pictures_due(int& slot);
void slow_picture_read(int slot, int w, int h, const uint8_t* rgba);
