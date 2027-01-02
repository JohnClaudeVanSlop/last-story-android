// wiikit runtime: pictures of a texture pack in place of the game's own. Packs are made for Dolphin: a file is named after the texture it
// stands for (tex1_WxH[_m]_HASH[_PALETTE]_FORMAT.dds), its size, format and the sums of its bytes and palette. Folder: the option
// hd-textures, or WIIKIT_HDTEX. A file is read by a thread of its own; until it is there the game's own texture is drawn.
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct HdPicture {
    unsigned format = 0;                                 // glTextureStorage2D's name for it (vkgl.h)
    int w = 0, h = 0;                                    // of the first level kept
    struct Level { int w, h; size_t at, bytes; };
    std::vector<Level> levels;
    std::vector<uint8_t> file;
    size_t bytes = 0;                                    // of the levels kept
    float read_ms = 0;
};
struct HdReady { uint32_t id, ups; std::shared_ptr<HdPicture> pic; };      // no picture: the file is of no use

void hdtex_begin(const char* folder);                    // looks through the folder in the background; null or "": off
bool hdtex_on();                                         // a folder was given
// The game's thread, at an upload: the texture's name, and if the pack has it, a note for the renderer. ups: which upload of this id.
void hdtex_note(uint32_t id, uint32_t ups, uint32_t fmt, int w, int h, bool mips, const uint8_t* src, size_t bytes, const uint8_t* pal, int entries);
// The renderer's thread
int hdtex_take(uint32_t id, uint32_t ups);               // the note: which of the pack's files, or -1
void hdtex_ask(int file, uint32_t id, uint32_t ups, int w, int h);      // read it; w, h: the game's own size
bool hdtex_ready(HdReady& out);                          // one that is read, if any
std::string hdtex_report();

// WIIKIT_HDMAKE=FOLDER: a pack made of the game's own textures, four times as large (WIIKIT_HDMAKE_SCALE), to test with
bool hdtex_making();
void hdtex_make(uint32_t fmt, int w, int h, bool mips, const uint8_t* src, size_t bytes, const uint8_t* pal, int entries, const uint8_t* rgba);
