// The Last Story — test spots (spots.cpp): a place the player plays for a test, from a snapshot, and back to their own
// moment. Their presses are kept by the game's own step, so that the same play can be repeated later.
#pragma once
#include <string>

struct SpotAsk {
    std::string state;                 // the spot's start moment
    std::string own;                   // the player's present moment goes here first; if it cannot be kept, nothing happens
    std::string nand;                  // a copy of the player's save folder, thrown away later: the game saves there in the spot
    std::string dir;                   // the recording goes here; it exists
    std::string info;
    double play = 60, most = 180;      // seconds of play wanted; the limit, cutscenes and all
    int heavy = 0;                     // so many slow seconds among them wanted, too
};
struct SpotPort {
    void (*count)();                   // the spot is there and stands still: 3, 2, 1, then spots_go
    void (*ended)(const std::string& dir, const std::string& facts);   // all is written ("name: value" lines); then spots_back
};
void spots_set_port(const SpotPort& p);            // both are called on threads of their own
bool spots_start(const SpotAsk& ask);              // snap.h's `told` hears whether the load went well; false: another is under way
void spots_failed();                               // `told` heard that it was not loaded: as if nothing had been asked
void spots_go();
void spots_stop();                                 // the player has had enough
bool spots_running();                              // from the load on, until the player's moment is back
bool spots_back(const std::string& own, const std::string& nand);  // the player's moment and their own save folder again

// ---- the game's side (tls.cpp)
void spots_install();                  // reads the tests' settings
void spots_loaded();                   // a snapshot has been loaded
struct ClassicState;
extern void (*spots_test_pad)(ClassicState&);            // tests on the PC (hunt.cpp): the controller, and each step
extern void (*spots_test_step)(bool cutscene);
void spots_frame(bool cutscene);       // a frame has ended (on the game's thread)
