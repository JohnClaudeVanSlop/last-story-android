// wiikit runtime — GX texture formats to RGBA8.
//
// Pixels are stored tile by tile in raster order, and in raster order inside
// each tile; every tile is 32 bytes (RGBA8: two 32-byte halves, AR then GB).
// Two details differ from the obvious reading and were measured against
// the hardware (wiikit.gxtex): I4 and I8 put the intensity in alpha too, and
// CMPR weights its interpolated colours 5/8 and 3/8, not 1/3 and 2/3.
#include "gxtex.h"
#include <cstring>

namespace {

struct Block { int w, h, bytes; };

Block block(uint32_t fmt) {
    switch (fmt) {
    case 0: case 8: case 14: return {8, 8, 32};
    case 1: case 2: case 9: return {8, 4, 32};
    case 6: return {4, 4, 64};
    default: return {4, 4, 32};             // IA8, RGB565, RGB5A3, C14X2
    }
}

// A pixel as the four bytes in memory: R, G, B, A (the processors here are all little-endian).
typedef uint32_t __attribute__((aligned(1), may_alias)) Px;
constexpr uint32_t OPAQUE = 0xFF000000u;
inline uint32_t c3(uint32_t v) { return v << 5 | v << 2 | v >> 1; }
inline uint32_t c4(uint32_t v) { return v << 4 | v; }
inline uint32_t c5(uint32_t v) { return v << 3 | v >> 2; }
inline uint32_t c6(uint32_t v) { return v << 2 | v >> 4; }
inline uint32_t be16(const uint8_t* p) { return (uint32_t)p[0] << 8 | p[1]; }
inline uint32_t grey(uint32_t i, uint32_t a) { return i * 0x010101u | a << 24; }

inline uint32_t rgb565(uint32_t v) { return c5(v >> 11 & 31) | c6(v >> 5 & 63) << 8 | c5(v & 31) << 16 | OPAQUE; }
inline uint32_t rgb5a3(uint32_t v) {
    const uint32_t whole = c5(v >> 10 & 31) | c5(v >> 5 & 31) << 8 | c5(v & 31) << 16 | OPAQUE;
    const uint32_t clear = c4(v >> 8 & 15) | c4(v >> 4 & 15) << 8 | c4(v & 15) << 16 | c3(v >> 12 & 7) << 24;
    const uint32_t which = 0u - (v >> 15 & 1);               // both made, one taken: no jump the processor has to guess
    return (whole & which) | (clear & ~which);
}
inline uint32_t ia8(uint32_t v) { return grey(v & 255, v >> 8); }     // high byte alpha, low byte intensity
inline uint32_t entry(const uint8_t* tlut, uint32_t tfmt, uint32_t i) {
    const uint32_t v = be16(tlut + 2 * i);
    return tfmt == 0 ? ia8(v) : tfmt == 1 ? rgb565(v) : rgb5a3(v);
}

// Every tile of BW x BH pixels and BYTES bytes; `tile` writes one, `row` pixels from line to line. Those over the right or
// the lower edge go through a tile of their own. A new place needs up to 100 MB of pixels in its first frame: hence no
// question asked for each of them.
template <int BW, int BH, int BYTES, class F> void tiles(int w, int h, const uint8_t* s, uint8_t* out, F tile) {
    for (int by = 0; by < h; by += BH) {
        Px* line = reinterpret_cast<Px*>(out + (size_t)by * (size_t)w * 4);
        for (int bx = 0; bx < w; bx += BW, s += BYTES) {
            if (bx + BW <= w && by + BH <= h) { tile(s, line + bx, (size_t)w); continue; }
            uint32_t t[BW * BH];
            tile(s, reinterpret_cast<Px*>(t), (size_t)BW);
            const int cols = w - bx < BW ? w - bx : BW, rows = h - by < BH ? h - by : BH;
            for (int y = 0; y < rows; ++y) std::memcpy(line + (size_t)y * (size_t)w + bx, t + y * BW, (size_t)cols * 4);
        }
    }
}
template <class F> void tiles16(int w, int h, const uint8_t* s, uint8_t* out, F pixel) {      // 4 x 4 of 16 bits
    tiles<4, 4, 32>(w, h, s, out, [pixel](const uint8_t* q, Px* o, size_t row) {
        for (int y = 0; y < 4; ++y, o += row, q += 8)
            for (int x = 0; x < 4; ++x) o[x] = pixel(be16(q + 2 * x));
    });
}

}  // namespace

bool gxtex_known(uint32_t fmt) { return fmt <= 6 || (fmt >= 8 && fmt <= 10) || fmt == 14; }
bool gxtex_is_ci(uint32_t fmt) { return fmt >= 8 && fmt <= 10; }
int gxtex_ci_entries(uint32_t fmt) { return fmt == 8 ? 16 : fmt == 9 ? 256 : 16384; }

size_t gxtex_size(uint32_t fmt, int w, int h) {
    Block b = block(fmt);
    return (size_t)((w + b.w - 1) / b.w) * ((h + b.h - 1) / b.h) * b.bytes;
}

void gxtex_decode(uint32_t fmt, int w, int h, const uint8_t* s, uint8_t* out, const uint8_t* tlut,
                  uint32_t tfmt) {
    uint32_t pal[256];                                       // of C4 and C8
    if (fmt == 8 || fmt == 9)
        for (uint32_t i = 0; i < (fmt == 8 ? 16u : 256u); ++i) pal[i] = entry(tlut, tfmt, i);
    switch (fmt) {
    case 0:                                                  // I4
        tiles<8, 8, 32>(w, h, s, out, [](const uint8_t* q, Px* o, size_t row) {
            for (int y = 0; y < 8; ++y, o += row, q += 4)
                for (int x = 0; x < 4; ++x) { o[2 * x] = (q[x] >> 4) * 0x11111111u; o[2 * x + 1] = (q[x] & 15u) * 0x11111111u; }
        });
        break;
    case 1:                                                  // I8
        tiles<8, 4, 32>(w, h, s, out, [](const uint8_t* q, Px* o, size_t row) {
            for (int y = 0; y < 4; ++y, o += row, q += 8)
                for (int x = 0; x < 8; ++x) o[x] = q[x] * 0x01010101u;
        });
        break;
    case 2:                                                  // IA4: alpha in the high nibble
        tiles<8, 4, 32>(w, h, s, out, [](const uint8_t* q, Px* o, size_t row) {
            for (int y = 0; y < 4; ++y, o += row, q += 8)
                for (int x = 0; x < 8; ++x) o[x] = grey(c4(q[x] & 15u), c4((uint32_t)q[x] >> 4));
        });
        break;
    case 3: tiles16(w, h, s, out, [](uint32_t v) { return ia8(v); }); break;
    case 4: tiles16(w, h, s, out, [](uint32_t v) { return rgb565(v); }); break;
    case 5: tiles16(w, h, s, out, [](uint32_t v) { return rgb5a3(v); }); break;
    case 6:                                                  // RGBA8: AR half, then GB half
        tiles<4, 4, 64>(w, h, s, out, [](const uint8_t* q, Px* o, size_t row) {
            for (int y = 0; y < 4; ++y, o += row, q += 8)
                for (int x = 0; x < 4; ++x) o[x] = q[2 * x + 1] | (uint32_t)q[32 + 2 * x] << 8 | (uint32_t)q[33 + 2 * x] << 16 | (uint32_t)q[2 * x] << 24;
        });
        break;
    case 8:                                                  // C4
        tiles<8, 8, 32>(w, h, s, out, [&pal](const uint8_t* q, Px* o, size_t row) {
            for (int y = 0; y < 8; ++y, o += row, q += 4)
                for (int x = 0; x < 4; ++x) { o[2 * x] = pal[q[x] >> 4]; o[2 * x + 1] = pal[q[x] & 15]; }
        });
        break;
    case 9:                                                  // C8
        tiles<8, 4, 32>(w, h, s, out, [&pal](const uint8_t* q, Px* o, size_t row) {
            for (int y = 0; y < 4; ++y, o += row, q += 8)
                for (int x = 0; x < 8; ++x) o[x] = pal[q[x]];
        });
        break;
    case 10: tiles16(w, h, s, out, [tlut, tfmt](uint32_t v) { return entry(tlut, tfmt, v & 0x3FFF); }); break;      // C14X2
    case 14:                                                 // CMPR: four 4x4 DXT1-like sub-blocks
        tiles<8, 8, 32>(w, h, s, out, [](const uint8_t* q, Px* o, size_t row) {
            for (int sb = 0; sb < 4; ++sb, q += 8) {
                const uint32_t k0 = be16(q), k1 = be16(q + 2);
                uint32_t c[4] = {rgb565(k0), rgb565(k1), 0, 0};
                const uint32_t r0 = c[0] & 255, g0 = c[0] >> 8 & 255, b0 = c[0] >> 16 & 255, r1 = c[1] & 255, g1 = c[1] >> 8 & 255, b1 = c[1] >> 16 & 255;
                if (k0 > k1) {
                    c[2] = (5 * r0 + 3 * r1) >> 3 | (5 * g0 + 3 * g1) >> 3 << 8 | (5 * b0 + 3 * b1) >> 3 << 16 | OPAQUE;
                    c[3] = (3 * r0 + 5 * r1) >> 3 | (3 * g0 + 5 * g1) >> 3 << 8 | (3 * b0 + 5 * b1) >> 3 << 16 | OPAQUE;
                } else {                                     // the fourth: the average, transparent
                    c[3] = (r0 + r1) / 2 | (g0 + g1) / 2 << 8 | (b0 + b1) / 2 << 16;
                    c[2] = c[3] | OPAQUE;
                }
                Px* p = o + (size_t)(sb >> 1) * 4 * row + (sb & 1) * 4;
                for (int y = 0; y < 4; ++y, p += row) {
                    const uint32_t bits = q[4 + y];
                    p[0] = c[bits >> 6]; p[1] = c[bits >> 4 & 3]; p[2] = c[bits >> 2 & 3]; p[3] = c[bits & 3];
                }
            }
        });
        break;
    default: return;
    }
}

bool gxtex_cmpr_solid(const uint8_t* s, size_t bytes) {
    uint32_t clear = 0;
    for (size_t i = 0; i + 8 <= bytes; i += 8) {
        uint32_t bits;
        std::memcpy(&bits, s + i + 4, 4);
        clear |= (0u - (uint32_t)(be16(s + i) <= be16(s + i + 2))) & bits & bits >> 1 & 0x55555555u;      // a pixel with 3 among the three-colour ones
    }
    return !clear;
}
size_t gxtex_bc1_size(int w, int h) { return (size_t)((w + 3) / 4) * (size_t)((h + 3) / 4) * 8; }
void gxtex_bc1(int w, int h, const uint8_t* s, uint8_t* out) {
    const int bw = (w + 3) / 4, bh = (h + 3) / 4;
    for (int ty = 0; ty < bh; ty += 2)
        for (int tx = 0; tx < bw; tx += 2)
            for (int sb = 0; sb < 4; ++sb, s += 8) {
                const int x = tx + (sb & 1), y = ty + (sb >> 1);
                if (x >= bw || y >= bh) continue;
                uint64_t v;
                std::memcpy(&v, s, 8);
                const uint64_t col = (v & 0x00FF00FFu) << 8 | (v >> 8 & 0x00FF00FFu);      // the colours: bytes turned; the pixels: pairs in each byte
                uint64_t px = v >> 32;
                px = (px >> 4 & 0x0F0F0F0Fu) | (px & 0x0F0F0F0Fu) << 4;
                px = (px >> 2 & 0x33333333u) | (px & 0x33333333u) << 2;
                v = col | px << 32;
                std::memcpy(out + ((size_t)y * (size_t)bw + (size_t)x) * 8, &v, 8);
            }
}
