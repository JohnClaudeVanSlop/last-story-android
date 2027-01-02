// wiikit runtime — the game's DATA partition, served from an extracted tree.
//
// `python -m wiikit.disc GAME.wbfs --extract DIR` writes sys/ (boot.bin,
// bi2.bin, apploader.img, main.dol, fst.bin) and files/. The partition is
// rebuilt from them as a map of regions: the system files at their fixed
// offsets and the DOL and FST where boot.bin puts them, then every file where
// the FST puts it. Reads anywhere else return zeros. A GameCube disc is laid
// out the same way, as a whole, but its offsets are in bytes where a Wii
// partition's are shifted right by 2.
#include "slow.h"
#include "disc.h"
#include "rt.h"
#include "video.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <thread>
#include <vector>
#ifndef _WIN32
#define _fseeki64 fseeko
#define _ftelli64 ftello
#endif

namespace {

struct Region { uint64_t off, size; std::string path; };
std::vector<Region> g_regions;
std::map<std::string, FILE*> g_files;
std::vector<uint8_t> g_boot, g_fst;
std::string g_root, g_over;
bool g_over_use = false;
uint64_t g_end = 0;                                  // of the last file
int g_shift = 2;                                     // offsets in boot.bin and the FST: >> 2 on the Wii

uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

void put32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

std::vector<uint8_t> slurp(const std::string& path) {
    std::vector<uint8_t> d;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return d;
    std::fseek(f, 0, SEEK_END);
    d.resize((size_t)std::ftell(f));
    std::fseek(f, 0, SEEK_SET);
    if (!d.empty() && std::fread(d.data(), 1, d.size(), f) != d.size()) d.clear();
    std::fclose(f);
    return d;
}

uint64_t file_size(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return 0;
    _fseeki64(f, 0, SEEK_END);
    uint64_t n = (uint64_t)_ftelli64(f);
    std::fclose(f);
    return n;
}

void add(uint64_t off, const std::string& path, uint64_t n) {
    if (n) g_regions.push_back({off, n, path});
}
void add(uint64_t off, const std::string& path) { add(off, path, file_size(path)); }

// walk the FST: directories hold [first child, one past the last entry]
void walk(const std::string& root) {
    const uint8_t* f = g_fst.data();
    uint32_t total = be32(f + 8);
    const char* names = (const char*)f + total * 12;
    std::vector<std::pair<uint32_t, std::string>> stack{{total, ""}};
    std::map<std::string, uint32_t> entry;
    uint64_t top = 0;
    for (uint32_t i = 1; i < total; ++i) {
        const uint8_t* e = f + i * 12;
        while (i >= stack.back().first) stack.pop_back();
        std::string name = names + (be32(e) & 0xFFFFFF);
        if (e[0]) stack.push_back({be32(e + 8), stack.back().second + name + "/"});
        else {
            const uint64_t off = (uint64_t)be32(e + 4) << g_shift;
            add(off, root + "/files/" + stack.back().second + name, be32(e + 8));   // opened when read
            top = std::max(top, off + be32(e + 8));
            if (!g_over.empty()) entry[stack.back().second + name] = i;
        }
    }
    if (g_over.empty()) return;
    const std::vector<uint8_t> list = slurp(g_over + "/files.txt");
    if (list.empty()) { rt_log("disc: nothing in %s", g_over.c_str()); return; }
    size_t n = 0, odd = 0;
    for (size_t at = 0; at < list.size();) {
        size_t end = at;
        while (end < list.size() && list[end] != '\n') ++end;
        std::string line((const char*)&list[at], end - at);
        at = end + 1;
        const size_t tab = line.find('\t');
        const uint64_t size = std::strtoull(line.c_str(), nullptr, 10);
        auto it = tab == std::string::npos ? entry.end() : entry.find(line.substr(tab + 1));
        top = (top + 0x7FFF) & ~0x7FFFull;
        if (it == entry.end() || !size || size > 0xFFFFFFFFu || (top + size) >> g_shift > 0xFFFFFFFFu) { ++odd; continue; }
        add(top, g_over + "/files/" + it->first, size);
        if (g_over_use) {
            put32(&g_fst[it->second * 12 + 4], (uint32_t)(top >> g_shift));
            put32(&g_fst[it->second * 12 + 8], (uint32_t)size);
        }
        top += size;
        ++n;
    }
    rt_log("disc: %zu files of %s %s%s", n, g_over.c_str(), g_over_use ? "in place of the disc's" : "are there, not used", odd ? "; lines left out!" : "");
}

}  // namespace

void disc_over(const char* dir, bool use) { g_over = dir ? dir : ""; g_over_use = use; }

bool disc_open(const char* dir) {
    std::string root = dir;
    g_root = root;
    g_regions.clear();
    g_boot = slurp(root + "/sys/boot.bin");
    g_fst = slurp(root + "/sys/fst.bin");
    if (g_boot.size() < 0x440 || g_fst.size() < 12) return false;
    g_shift = disc_is_gamecube() ? 0 : 2;
    add(0, root + "/sys/boot.bin");
    add(0x440, root + "/sys/bi2.bin");
    add(0x2440, root + "/sys/apploader.img");
    add((uint64_t)be32(&g_boot[0x420]) << g_shift, root + "/sys/main.dol");
    add((uint64_t)be32(&g_boot[0x424]) << g_shift, root + "/sys/fst.bin");
    walk(root);
    std::sort(g_regions.begin(), g_regions.end(), [](const Region& a, const Region& b) { return a.off < b.off; });
    g_end = g_regions.empty() ? 0 : g_regions.back().off + g_regions.back().size;
    return true;
}

size_t disc_read(uint64_t off, void* dst, size_t n) {
    uint8_t* out = static_cast<uint8_t*>(dst);
    std::memset(out, 0, n);
    // a state kept with other files (disc_over) that are gone since: not silence and zeros, but a word
    while (g_end && off >= g_end)
        if (!video_ask("A game file is missing", "This file of the game is missing or damaged:\n\nundub\n\nCopy the game's files to the device again. Your saves are not touched.", "Try again", "Quit"))
            for (;;) std::this_thread::sleep_for(std::chrono::seconds(1));
    auto it = std::upper_bound(g_regions.begin(), g_regions.end(), off,
                               [](uint64_t o, const Region& r) { return o < r.off; });
    if (it != g_regions.begin()) --it;
    for (; it != g_regions.end() && it->off < off + n; ++it) {
        uint64_t a = std::max(off, it->off), b = std::min(off + n, it->off + it->size);
        if (a >= b) continue;
        FILE*& f = g_files[it->path];
        // WIIKIT_DISCLOG=1: each file when first read; =all: every read
        static const char* log = std::getenv("WIIKIT_DISCLOG");
        if (log && !std::strcmp(log, "all"))
            rt_log("disc: %s +%llX %llX", it->path.c_str(), (unsigned long long)(a - it->off), (unsigned long long)(b - a));
        if (!f) {
            if (log && std::strcmp(log, "all")) rt_log("disc: %s", it->path.c_str());
        }
        // A file that is not there, or stops too soon: zeros in its place make a game fall much later, and nobody knows why. A card that
        // was slow to wake comes back by itself; else the player is told which file, and the game waits.
        size_t got = 0;
        for (int tries = 0;; ++tries) {
            if (!f) f = std::fopen(it->path.c_str(), "rb");
            if (f) {
                _fseeki64(f, (int64_t)(a - it->off), SEEK_SET);
                got = std::fread(out + (a - off), 1, (size_t)(b - a), f);
                if (got == b - a) break;
                std::fclose(f);
                f = nullptr;
            }
            std::memset(out + (a - off), 0, (size_t)(b - a));
            if (tries < 5) { std::this_thread::sleep_for(std::chrono::milliseconds(200)); continue; }
            const std::string name = it->path.substr(std::min(it->path.size(), g_root.size() + 1));
            rt_log("disc: %s: %zu of %zu bytes at %llX: missing or cut off", name.c_str(), got, (size_t)(b - a), (unsigned long long)(a - it->off));
            if (!video_ask("A game file is missing", "This file of the game is missing or damaged:\n\n" + name + "\n\nCopy the game's files to the device again. Your saves are not touched.", "Try again", "Quit"))
                for (;;) std::this_thread::sleep_for(std::chrono::seconds(1));       // the window's thread ends the program
        }
        g_disc_bytes += got;
    }
    return n;
}

const std::vector<uint8_t>& disc_boot() { return g_boot; }
bool disc_is_gamecube() { return g_boot.size() >= 0x20 && be32(&g_boot[0x1C]) == 0xC2339F3Du; }
const std::vector<uint8_t>& disc_fst() { return g_fst; }
size_t disc_regions() { return g_regions.size(); }
