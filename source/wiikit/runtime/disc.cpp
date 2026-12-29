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
std::string g_root;
int g_shift = 2;                                     // offsets in boot.bin and the FST: >> 2 on the Wii

uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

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
    for (uint32_t i = 1; i < total; ++i) {
        const uint8_t* e = f + i * 12;
        while (i >= stack.back().first) stack.pop_back();
        std::string name = names + (be32(e) & 0xFFFFFF);
        if (e[0]) stack.push_back({be32(e + 8), stack.back().second + name + "/"});
        else add((uint64_t)be32(e + 4) << g_shift, root + "/files/" + stack.back().second + name, be32(e + 8));   // opened when read
    }
}

}  // namespace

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
    return true;
}

size_t disc_read(uint64_t off, void* dst, size_t n) {
    uint8_t* out = static_cast<uint8_t*>(dst);
    std::memset(out, 0, n);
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
