// wiikit runtime — in-between frames: which draw of a frame is which draw of
// the frame before, and the XF memory halfway between the two.
//
// The game's logic is left alone. The renderer (video.cpp) keeps what each
// draw of a frame read from XF memory; once the next frame is drawn, that
// frame's record is drawn a second time into buffers of its own, with each
// draw's matrices halfway to where the same draw was a frame earlier. No GL
// and no guest memory here: inbetween_test.cpp runs it alone.
//
// The camera's motion is found first (most of a scene stands still) and
// halved as a motion: half the turn, half the way. What is left of each
// draw's own motion, seen from the new camera, is averaged. So what stands
// still is exactly where a camera halfway would see it, whatever was matched
// and whatever was not, and what touched still touches. (Averaging the
// matrices as they are stretches the picture along the turn's axis by
// 1 / cos(turn / 2), every other picture.)
#pragma once
#include "video.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace ib {

struct Mat { float m[3][4]; };

inline void mul(const Mat& a, const float p[3], float o[3]) {
    for (int r = 0; r < 3; ++r) o[r] = a.m[r][0] * p[0] + a.m[r][1] * p[1] + a.m[r][2] * p[2] + a.m[r][3];
}
inline Mat mul(const Mat& a, const Mat& b) {
    Mat o;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c)
            o.m[r][c] = a.m[r][0] * b.m[0][c] + a.m[r][1] * b.m[1][c] + a.m[r][2] * b.m[2][c] + (c == 3 ? a.m[r][3] : 0.0f);
    return o;
}
inline bool invert(const Mat& a, Mat& o) {
    const auto& m = a.m;
    double c00 = (double)m[1][1] * m[2][2] - (double)m[1][2] * m[2][1], c01 = (double)m[1][2] * m[2][0] - (double)m[1][0] * m[2][2],
           c02 = (double)m[1][0] * m[2][1] - (double)m[1][1] * m[2][0], det = m[0][0] * c00 + m[0][1] * c01 + m[0][2] * c02;
    double size = 0;
    for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) size = std::max(size, (double)std::fabs(m[r][c]));
    if (!(std::fabs(det) > 1e-6 * size * size * size)) return false;       // flat, or not a number
    double i[3][3] = {{c00, (double)m[0][2] * m[2][1] - (double)m[0][1] * m[2][2], (double)m[0][1] * m[1][2] - (double)m[0][2] * m[1][1]},
                      {c01, (double)m[0][0] * m[2][2] - (double)m[0][2] * m[2][0], (double)m[0][2] * m[1][0] - (double)m[0][0] * m[1][2]},
                      {c02, (double)m[0][1] * m[2][0] - (double)m[0][0] * m[2][1], (double)m[0][0] * m[1][1] - (double)m[0][1] * m[1][0]}};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) o.m[r][c] = (float)(i[r][c] / det);
        o.m[r][3] = (float)(-(i[r][0] * m[0][3] + i[r][1] * m[1][3] + i[r][2] * m[2][3]) / det);
    }
    return true;
}

// One draw, and where in the frame's pool the XF words it reads are kept:
// the 4-word rows of 0x000 (positions and texture coordinates), the 3-word
// rows of 0x400 (normals), the 4-word rows of 0x500 (the second texture
// matrices), the lights at 0x600, in this order, lowest first.
struct Draw {
    uint64_t mesh = 0;                 // what it is, its vertices sampled
    uint64_t shape = 0;                // the same without them
    uint64_t mats = 0;                 // position matrices, by first row
    uint64_t rows = 0, wrap = 0;       // rows of 0x000; those that scroll a texture
    uint64_t post = 0;
    uint64_t seen_post = 0;            // of those: they take a place as the camera sees it (a shadow is looked up so, in some places)
    uint32_t nrows = 0;
    uint8_t lights = 0;
    bool ortho = false;
    uint16_t pass = 0;                 // EFB copies made before it in the frame
    uint32_t at = 0, verts = 0;
    float proj[6] = {};
    float eye[3] = {};                 // its first vertex, transformed
    int match = -1;                    // the same draw a frame earlier
    int was = -1;                      // which one it was taken for at first, and let go
    bool camera = false;               // unmatched: moved with the camera alone
    bool known = false, still = false; // matched, and the camera known: did it stand still in the world?
    bool leapt = false;                // left unmatched, for it went further than one may start with
    float went[3] = {};                // that way, as this frame's camera sees it: gone again, it was no other one
    uint32_t prog = 0;                 // the renderer's: program, first vertex in the ring
    int32_t base = -1;
    const uint8_t* vtx = nullptr;      // its vertices, one piece after another
    const uint8_t* counts = nullptr;   // of each piece (u32), as VC_DRAW has them
    uint32_t npieces = 0;
    bool small = false;                // SVtx, not GVtx
    uint64_t reads = 0;                // passes of this frame (the first 64) whose copies it reads: a shadow map, among others
};

struct Frame {
    std::vector<Draw> draws;
    std::vector<float> pool;
    std::vector<bool> to_texture;      // each pass: does it end in a copy to a texture?
    std::vector<uint32_t> copied;      // and where to
    void clear() { draws.clear(); pool.clear(); to_texture.clear(); copied.clear(); }
};

inline uint64_t mix(uint64_t h, uint64_t v) {
    h = (h ^ v) * 0xFF51AFD7ED558CCDull;
    return h ^ h >> 32;
}

template <class F> void each_bit(uint64_t mask, F f) {
    while (mask) { int i = __builtin_ctzll(mask); mask &= mask - 1; f(i); }
}

// what the draw reads from XF memory, copied to the frame's pool
inline void capture(Frame& f, Draw& d, const uint32_t* xf) {
    d.at = (uint32_t)f.pool.size();
    auto take = [&](uint32_t a, int n) {
        size_t o = f.pool.size();
        f.pool.resize(o + (size_t)n);
        std::memcpy(&f.pool[o], &xf[a], 4u * (size_t)n);
    };
    each_bit(d.rows, [&](int r) { take((uint32_t)r * 4, 4); });
    each_bit(d.nrows, [&](int r) { take(0x400u + (uint32_t)r * 3, 3); });
    each_bit(d.post, [&](int r) { take(0x500u + (uint32_t)r * 4, 4); });
    each_bit(d.lights, [&](int l) { take(0x600u + (uint32_t)l * 16, 16); });
}

inline Mat matrix_of(const Frame& f, const Draw& d, int m) {      // position matrix m, from the pool
    Mat o{};
    for (int r = 0; r < 3; ++r) {
        int k = m + r;
        if (k > 63 || !(d.rows >> k & 1)) continue;
        int before = __builtin_popcountll(d.rows & ((1ull << k) - 1));
        std::memcpy(o.m[r], &f.pool[d.at + (size_t)before * 4], 16);
    }
    return o;
}

inline float len(const float v[3]) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }
// how far apart two points look from the eye: the angle (for small ones) and
// the change of distance, in one scale-free number
inline float apart(const float a[3], const float b[3]) {
    float d[3] = {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
    float n = std::max(len(a), len(b));
    return n > 0 ? len(d) / n : 0.0f;
}

// half of a rigid motion: half the turn about its axis, the eye half the way
inline bool halve(const Mat& d, Mat& h) {
    const auto& m = d.m;
    for (int a = 0; a < 3; ++a)
        for (int b = a; b < 3; ++b) {
            float dot = m[0][a] * m[0][b] + m[1][a] * m[1][b] + m[2][a] * m[2][b];
            if (!(std::fabs(dot - (a == b ? 1.0f : 0.0f)) < 0.01f)) return false;
        }
    // the quaternion of the turn, and that of half of it: (1 + w, v), made 1 long
    float w = std::sqrt(std::max(0.0f, 1 + m[0][0] + m[1][1] + m[2][2])) / 2;
    if (w < 0.5f) return false;                        // over 120 degrees: no pan
    float q[4] = {1 + w, (m[2][1] - m[1][2]) / (4 * w), (m[0][2] - m[2][0]) / (4 * w), (m[1][0] - m[0][1]) / (4 * w)};
    float n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    for (float& k : q) k /= n;
    float a = q[0], x = q[1], y = q[2], z = q[3];
    h = Mat{{{1 - 2 * (y * y + z * z), 2 * (x * y - a * z), 2 * (x * z + a * y), 0},
             {2 * (x * y + a * z), 1 - 2 * (x * x + z * z), 2 * (y * z - a * x), 0},
             {2 * (x * z - a * y), 2 * (y * z + a * x), 1 - 2 * (x * x + y * y), 0}}};
    float c[3], o[3];                                  // the last eye's place, seen from this one, halved
    for (int i = 0; i < 3; ++i) c[i] = -(m[0][i] * m[0][3] + m[1][i] * m[1][3] + m[2][i] * m[2][3]) / 2;
    mul(h, c, o);
    for (int i = 0; i < 3; ++i) h.m[i][3] = -o[i];
    return true;
}

enum Skip { DRAWN = 0, SKIP_FIRST, SKIP_FLAT, SKIP_CUT, SKIP_MATCH, SKIP_FAST, SKIP_LATE, SKIP_BEHIND, SKIP_SCENE, SKIP_KINDS };

struct Result {
    Skip skip = DRAWN;
    int solid = 0, exact = 0, similar = 0, moved_by_camera = 0, left = 0;    // perspective draws, and what became of them
    uint64_t verts = 0, verts_matched = 0;
    int along = 0;                     // parts that began with a long step beside another that goes the same way
    int running = 0, leapt = 0;        // parts on their way with long steps (see `runs`), and those let go at their first one
    int ortho = 0, ortho_matched = 0;                                        // those drawn into textures
    bool have_camera = false;
    Mat camera{};                      // the world as the camera sees it: this frame's place to the last one's
    bool rigid = false;                // it is a turn and a move, and these are known:
    Mat half{}, back{};                // half of it; the last frame's place to this one's
    float turn = 0, jump = 0;          // the camera's turn (radians); the median draw's apparent motion
    uint64_t scenes = 0;               // passes with something seen by the camera: a copy of those is looked up by the screen's places
    uint64_t refit = 0;                // passes: a texture is drawn through another projection than a frame ago (a shadow map fitted anew)
};

struct Tuning {
    float cut_turn = 0.45f;            // a camera that turns more than this in a frame has cut (26 degrees)
    float cut_jump = 0.40f;            // the same for the median draw's apparent motion
    float cut_ratio = 5.0f, cut_floor = 0.06f;   // or: this many times the last frame's motion, above the floor
    float min_match = 0.40f;           // share of matched perspective draws below which nothing is certain
    float far_off = 0.35f;             // a matched draw that moved more than this against the camera is another one
    float still = 0.002f;              // less than this against the camera: it stands still
    float start = 0.02f;               // what stood still a frame ago does not start with more than this: another one
    float fresh = 0.10f;               // the same for one first seen a frame ago
    float turned = 0.05f;              // of twins at about one place: what a turn weighs against a distance
    float spun = 1.0f;                 // and turned by more than this (60 degrees), it is no twin that moved
    bool run_on = true;                // false: such are only counted, for comparing
    float same_way = 0.35f;            // a second step like the first: they differ by no more than this share of the longer one
    float beside = 0.35f;              // parts of one figure stand no further from each other
    float refit = 0.05f;               // a projection into a texture that changed by more than this was set anew
};

// The draws of `now` matched with those of `old`. last_jump: the last
// frame's median motion (a cut is a jump out of nowhere, a fast pan is not).
inline Result match(Frame& now, const Frame& old, float last_jump, const Tuning& t = Tuning()) {
    Result res;
    for (Draw& d : now.draws) { d.match = d.was = -1; d.camera = d.leapt = false; }
    auto wanted = [](const Frame& f, const Draw& d) {      // 2D straight to the screen is left alone
        return !d.ortho || (d.pass < f.to_texture.size() && f.to_texture[d.pass]);
    };
    auto fits = [](const Draw& a, const Draw& b) {
        return a.rows == b.rows && a.mats == b.mats && a.nrows == b.nrows && a.post == b.post && a.lights == b.lights;
    };
    std::vector<uint8_t> used(old.draws.size(), 0);
    using Groups = std::unordered_map<uint64_t, std::vector<int>>;
    auto group = [&](const Frame& f, bool mesh, auto free) {
        Groups g;
        for (size_t i = 0; i < f.draws.size(); ++i)
            if (free((int)i) && wanted(f, f.draws[i])) g[mesh ? f.draws[i].mesh : f.draws[i].shape].push_back((int)i);
        return g;
    };
    auto old_free = [&](int i) { return !used[(size_t)i]; };
    auto now_free = [&](int i) { return now.draws[(size_t)i].match < 0; };

    // 1. meshes drawn once in both frames: certain
    Groups gn = group(now, true, now_free), go = group(old, true, old_free);
    for (auto& [key, list] : gn) {
        auto it = go.find(key);
        if (list.size() != 1 || it == go.end() || it->second.size() != 1) continue;
        Draw& d = now.draws[(size_t)list[0]];
        if (!fits(d, old.draws[(size_t)it->second[0]])) continue;
        d.match = it->second[0];
        used[(size_t)d.match] = 1;
    }

    // 2. the camera: most of a scene stands still, so one motion explains
    // most draws. Each sampled draw proposes its own; the most seconded wins.
    std::vector<int> sure;
    for (size_t i = 0; i < now.draws.size(); ++i)
        if (now.draws[i].match >= 0 && !now.draws[i].ortho) sure.push_back((int)i);
    // a scene of one repeated mesh has no unique ones: draws in order, then
    if (sure.size() < 4)
        for (auto& [key, list] : gn) {
            auto it = go.find(key);
            if (it == go.end() || it->second.size() != list.size()) continue;
            for (size_t k = 0; k < list.size(); ++k) {
                Draw& d = now.draws[(size_t)list[k]];
                if (d.match >= 0 || d.ortho || used[(size_t)it->second[k]] || !fits(d, old.draws[(size_t)it->second[k]])) continue;
                d.match = it->second[k];
                used[(size_t)d.match] = 1;
                sure.push_back(list[k]);
            }
        }
    size_t step = std::max<size_t>(1, sure.size() / 256), best = 0, asked = 0;
    for (size_t k = 0; k < sure.size(); k += step) ++asked;
    size_t cstep = std::max<size_t>(step, sure.size() / 48);
    // A character is many draws that turn as one, and can outvote the few of
    // the place it stands in: a vote counts by how far apart its voters are.
    // (No more than four times the usual distance: a sky is not all there is.)
    std::vector<float> far;
    for (int i : sure) far.push_back(len(now.draws[(size_t)i].eye));
    if (!far.empty()) std::nth_element(far.begin(), far.begin() + (ptrdiff_t)(far.size() / 2), far.end());
    const double reach = far.empty() ? 1.0 : 4.0 * far[far.size() / 2];
    double best_score = -1;
    for (size_t k = 0; k < sure.size(); k += cstep) {
        const Draw& d = now.draws[(size_t)sure[k]];
        if (!d.mats) continue;
        int m = __builtin_ctzll(d.mats);
        Mat inv;
        if (!invert(matrix_of(now, d, m), inv)) continue;
        Mat c = mul(matrix_of(old, old.draws[(size_t)d.match], m), inv);
        size_t votes = 0;
        double sum[3] = {}, squares = 0;
        for (size_t j = 0; j < sure.size(); j += step) {
            const Draw& e = now.draws[(size_t)sure[j]];
            const Draw& eo = old.draws[(size_t)e.match];
            float p[3];
            mul(c, e.eye, p);
            if (!e.mats || apart(p, eo.eye) > 0.002f) continue;
            // the place alone is not enough: in a still scene a turning arm's
            // motion takes everything near it to about the right place
            int em = __builtin_ctzll(e.mats);
            Mat a = mul(c, matrix_of(now, e, em)), b = matrix_of(old, eo, em);
            float off = 0, size = 0;
            for (int r = 0; r < 3; ++r)
                for (int col = 0; col < 3; ++col) {
                    off = std::max(off, std::fabs(a.m[r][col] - b.m[r][col]));
                    size = std::max(size, std::fabs(b.m[r][col]));
                }
            if (off > 0.002f * size) continue;
            ++votes;
            for (int r = 0; r < 3; ++r) { sum[r] += e.eye[r]; squares += (double)e.eye[r] * e.eye[r]; }
        }
        if (votes < 3) continue;
        double n = (double)votes, spread = squares / n - (sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]) / (n * n);
        double score = n * (std::min(std::sqrt(std::max(0.0, spread)), reach) + 1e-3 * reach);
        if (score > best_score) { best_score = score; best = votes; res.camera = c; }
    }
    res.have_camera = best >= 3 && best * 20 >= asked;
    if (res.have_camera) {
        const auto& m = res.camera.m;
        float cosine = (m[0][0] + m[1][1] + m[2][2] - 1) / 2;
        res.turn = std::acos(std::clamp(cosine, -1.0f, 1.0f));
        res.rigid = halve(res.camera, res.half) && invert(res.camera, res.back);
    }

    // The same mesh stands in many places (a hall's pillars), and which of them
    // are drawn changes as the camera turns: one goes out as another comes in,
    // and the two are not one that moved. Taken for one, it would stand halfway
    // between them for a picture. So a pair must be likely: at the same place
    // of the world or of the screen, or moving on from a motion it had.
    auto world = [&](const Draw& d, const Draw& o) {       // its own motion, the camera's taken off
        float p[3];
        mul(res.camera, d.eye, p);
        return apart(p, o.eye);
    };
    // How differently two draws of one mesh are turned (and sized): 0 not at all, 1 by 60 degrees. The first vertex alone
    // does not tell rings that spin about one middle from each other: each was taken for its neighbour for a picture.
    auto turned = [&](const Draw& d, const Draw& o) {
        if (!d.mats) return 0.0f;
        const int m = __builtin_ctzll(d.mats);
        Mat a = matrix_of(now, d, m);
        const Mat b = matrix_of(old, o, m);
        if (res.have_camera && !d.ortho) a = mul(res.camera, a);
        float off = 0, size = 0;
        for (int c = 0; c < 3; ++c) {                      // each axis: how far its end is from where it was
            float s = 0, n = 0, k = 0;
            for (int r = 0; r < 3; ++r) { s += (a.m[r][c] - b.m[r][c]) * (a.m[r][c] - b.m[r][c]); n += b.m[r][c] * b.m[r][c]; k += a.m[r][c] * a.m[r][c]; }
            off = std::max(off, s);
            size = std::max({size, n, k});
        }
        return size > 0 ? std::sqrt(off / size) : 0.0f;
    };
    // What stood still and starts to turn about its own middle, at the size it had, has not become another one, however far its first vertex went.
    auto spins = [&](const Draw& d, const Draw& o, float most) {
        if (!d.mats || d.mesh != o.mesh) return false;
        const float turn = turned(d, o);
        if (!(turn >= t.start && turn <= t.spun)) return false;
        const int m = __builtin_ctzll(d.mats);
        const Mat a = mul(res.camera, matrix_of(now, d, m)), b = matrix_of(old, o, m);
        for (int c = 0; c < 3; ++c) {                      // turned, not grown (a shock wave)
            const float k[3] = {a.m[0][c], a.m[1][c], a.m[2][c]}, l[3] = {b.m[0][c], b.m[1][c], b.m[2][c]};
            if (!(std::fabs(len(k) - len(l)) <= 0.05f * std::max(len(k), len(l)))) return false;
        }
        const float p[3] = {a.m[0][3], a.m[1][3], a.m[2][3]}, q[3] = {b.m[0][3], b.m[1][3], b.m[2][3]};
        return apart(p, q) < most;
    };
    auto likely = [&](const Draw& d, const Draw& o) {
        if (!res.have_camera || d.ortho || apart(d.eye, o.eye) < t.still) return true;
        return world(d, o) <= (!o.known ? t.fresh : o.still ? t.start : t.far_off) || (world(d, o) <= t.far_off && spins(d, o, t.start));
    };
    // A part of a figure (several bones move it), there once in both frames: an arm may swing out of rest at once. Left behind, its
    // sleeve was torn for a picture (hall, 27 Dec). The rule for what stood still is for pillars and the like: one matrix each.
    auto limb = [&](const Draw& d, const Draw& o) {
        if (d.mesh != o.mesh || !(d.mats & (d.mats - 1))) return false;
        const auto n = gn.find(d.mesh), was = go.find(d.mesh);
        return n != gn.end() && was != go.end() && n->second.size() == 1 && was->second.size() == 1 && world(d, o) <= t.fresh && turned(d, o) <= t.spun;
    };
    // What is there once in each frame and starts at once with a long step is let go, for it may be another one. If it takes a
    // second step like the first, it is the same one, running: else a blade or a runner faster than `fresh` was let go in
    // every picture and moved at half the pace of all the rest (29 Dec 2026).
    auto way = [&](const Draw& d, const Draw& o, float v[3]) {
        mul(res.camera, d.eye, v);
        for (int k = 0; k < 3; ++k) v[k] -= o.eye[k];
    };
    auto runs = [&](const Draw& d, const Draw& o) {
        if (!o.leapt || world(d, o) > t.far_off || turned(d, o) > t.spun) return false;
        float v[3], off[3];
        way(d, o, v);
        for (int k = 0; k < 3; ++k) off[k] = v[k] - o.went[k];
        return len(off) <= t.same_way * std::max(len(v), len(o.went));
    };
    if (res.have_camera)
        for (Draw& d : now.draws)
            if (d.match >= 0 && !likely(d, old.draws[(size_t)d.match]) && !limb(d, old.draws[(size_t)d.match])) {
                d.was = d.match;
                used[(size_t)d.match] = 0;
                d.match = -1;
            }
    // those that stand still first, so that no other takes their place
    if (res.have_camera) {
        gn = group(now, true, now_free);
        go = group(old, true, old_free);
        for (auto& [key, list] : gn) {
            auto it = go.find(key);
            if (it == go.end() || it->second.size() * list.size() > 100000) continue;
            for (int i : list) {
                Draw& d = now.draws[(size_t)i];
                if (d.ortho || !d.mats) continue;
                const int m = __builtin_ctzll(d.mats);
                for (int j : it->second) {
                    const Draw& o = old.draws[(size_t)j];
                    if (used[(size_t)j] || !fits(d, o) || world(d, o) >= t.still) continue;
                    // two at one place, turned or mirrored: the same way round
                    const Mat a = mul(res.camera, matrix_of(now, d, m)), b = matrix_of(old, o, m);
                    float off = 0, size = 0;
                    for (int r = 0; r < 3; ++r)
                        for (int c = 0; c < 3; ++c) {
                            off = std::max(off, std::fabs(a.m[r][c] - b.m[r][c]));
                            size = std::max(size, std::fabs(b.m[r][c]));
                        }
                    if (off > 0.01f * size) continue;
                    d.match = j;
                    used[(size_t)j] = 1;
                    break;
                }
            }
        }
    }

    // 3. meshes drawn several times: each to the nearest of last frame's,
    // seen through the camera's motion; 4. the same for draws whose vertices
    // changed (made by the CPU: particles, cloth), by shape alone
    auto distance = [&](const Draw& d, const Draw& o) {
        float a = apart(d.eye, o.eye);
        if (!res.have_camera || d.ortho) return a;
        float p[3];
        mul(res.camera, d.eye, p);
        return std::min(a, apart(p, o.eye));
    };
    // twins of one mesh, few enough to compare all with all: as they come, if as many come as before and all of them fit so
    // at least as well; else the likeliest pair first, whatever their order
    struct Pair { float cost; int d, o; };
    std::vector<Pair> pairs;
    auto twins = [&](const std::vector<int>& list, const std::vector<int>& cand) {
        pairs.clear();
        double in_order = 0, sorted = 0;
        size_t fit = 0, found = 0;
        for (size_t x = 0; x < list.size(); ++x) {
            const int i = list[x];
            const Draw& d = now.draws[(size_t)i];
            for (size_t y = 0; y < cand.size(); ++y) {
                const int j = cand[y];
                const Draw& o = old.draws[(size_t)j];
                if (used[(size_t)j] || !fits(d, o)) continue;
                const float turn = turned(d, o);
                const float cost = distance(d, o) + t.turned * turn;
                if (!(turn <= t.spun) || !std::isfinite(cost)) continue;
                const bool ok = likely(d, o);
                if (ok) pairs.push_back({cost, i, j});
                // (three or more that all go on from where they were, turning: they may start faster than one alone)
                if (x == y && list.size() == cand.size() && (ok || (list.size() >= 3 && turn >= t.start && spins(d, o, t.fresh)))) { in_order += (double)cost * cost; ++fit; }
            }
        }
        std::sort(pairs.begin(), pairs.end(), [](const Pair& a, const Pair& b) { return a.cost != b.cost ? a.cost < b.cost : a.d != b.d ? a.d < b.d : a.o < b.o; });
        for (const Pair& p : pairs) {
            Draw& d = now.draws[(size_t)p.d];
            if (d.match >= 0 || used[(size_t)p.o]) continue;
            d.match = p.o;
            used[(size_t)p.o] = 1;
            sorted += (double)p.cost * p.cost;
            ++found;
        }
        if (fit < list.size() || (found == fit && sorted < in_order)) return;
        for (size_t k = 0; k < list.size(); ++k) now.draws[(size_t)list[k]].match = cand[k];      // (all of cand are used then, now as before)
        for (int j : cand) used[(size_t)j] = 1;
    };
    for (bool mesh : {true, false}) {
        gn = group(now, mesh, now_free);
        go = group(old, mesh, old_free);
        for (auto& [key, list] : gn) {
            auto it = go.find(key);
            if (it == go.end()) continue;
            const std::vector<int>& cand = it->second;
            if (mesh && cand.size() + list.size() > 2 && cand.size() * list.size() <= 4096) { twins(list, cand); continue; }
            bool in_order = cand.size() * list.size() > 100000;        // too many to compare: as they come
            size_t c0 = 0;
            for (size_t k = 0; k < list.size(); ++k) {
                Draw& d = now.draws[(size_t)list[k]];
                int pick = -1;
                float near = mesh ? 1e30f : t.far_off;
                if (in_order) {
                    if (k < cand.size() && fits(d, old.draws[(size_t)cand[k]])) pick = cand[k];
                } else {
                    while (c0 < cand.size() && used[(size_t)cand[c0]]) ++c0;
                    for (size_t j = c0; j < cand.size(); ++j) {
                        if (used[(size_t)cand[j]] || !fits(d, old.draws[(size_t)cand[j]])) continue;
                        float a = distance(d, old.draws[(size_t)cand[j]]);
                        if (!mesh && a < near && d.mesh == old.draws[(size_t)cand[j]].mesh && turned(d, old.draws[(size_t)cand[j]]) > t.spun) continue;   // (twins)
                        if (a < near && likely(d, old.draws[(size_t)cand[j]])) { near = a; pick = cand[j]; if (a == 0) break; }
                    }
                }
                if (pick < 0) continue;
                d.match = pick;
                used[(size_t)pick] = 1;
            }
        }
    }

    // 5. those let go above that found no other one, and whose first choice nobody else took: runners, if they go on as they began
    for (Draw& d : now.draws) {
        if (d.match >= 0 || d.was < 0 || used[(size_t)d.was] || d.ortho || !res.rigid) continue;
        const Draw& o = old.draws[(size_t)d.was];
        if (runs(d, o)) {
            ++res.running;
            if (t.run_on) { d.match = d.was; used[(size_t)d.was] = 1; continue; }
        }
        if (world(d, o) > t.far_off) continue;
        float v[3];
        way(d, o, v);
        for (int r = 0; r < 3; ++r) d.went[r] = res.back.m[r][0] * v[0] + res.back.m[r][1] * v[1] + res.back.m[r][2] * v[2];
        d.leapt = true;
        ++res.leapt;
    }
    // 6. what leapt just now beside something joined that goes the same way: the hand of an arm that swings. Without it the hand stood
    // where it will be a picture later, torn off, in the first picture of the movement.
    if (t.run_on && res.leapt) {
        struct Mover { int d; float v[3]; };
        std::vector<Mover> movers;
        for (size_t i = 0; i < now.draws.size(); ++i) {
            const Draw& d = now.draws[i];
            if (d.match < 0 || d.ortho || !d.mats || world(d, old.draws[(size_t)d.match]) < t.start) continue;
            Mover m{(int)i, {}};
            way(d, old.draws[(size_t)d.match], m.v);
            movers.push_back(m);
        }
        for (size_t had = movers.size() + 1; had != movers.size();) {              // the forearm goes with the arm, the hand with the forearm
            had = movers.size();
            for (size_t i = 0; i < now.draws.size(); ++i) {
                Draw& d = now.draws[i];
                if (!d.leapt || d.match >= 0 || used[(size_t)d.was] || !d.mats) continue;
                const Draw& o = old.draws[(size_t)d.was];
                Mover m{(int)i, {}};
                way(d, o, m.v);
                for (size_t k = 0; k < movers.size(); ++k) {
                    const Draw& e = now.draws[(size_t)movers[k].d];
                    float off[3];
                    for (int r = 0; r < 3; ++r) off[r] = m.v[r] - movers[k].v[r];
                    if (len(off) > t.same_way * std::max(len(m.v), len(movers[k].v)) || apart(d.eye, e.eye) > t.beside || turned(d, o) > t.spun) continue;
                    d.match = d.was;
                    d.leapt = false;
                    used[(size_t)d.was] = 1;
                    --res.leapt;
                    ++res.along;
                    movers.push_back(m);
                    break;
                }
            }
        }
    }

    // A texture drawn through another projection than a frame ago: the game has fitted its shadow map to other things. The map
    // and the matrices it is looked up with changed together, and halfway between them the two no longer meet: the shadow
    // fell somewhere else for a picture. So both stay as this frame has them.
    int seen[64] = {}, anew[64] = {};
    uint64_t drawn = 0;                                    // passes with any draw
    for (const Draw& d : now.draws) {
        if (d.pass < 64) { drawn |= 1ull << d.pass; if (!d.ortho) res.scenes |= 1ull << d.pass; }
        if (!d.ortho || d.match < 0 || d.pass >= 64 || !wanted(now, d)) continue;
        const Draw& o = old.draws[(size_t)d.match];
        if (!o.ortho) continue;
        float off = 0;
        for (int i = 0; i < 6; i += 2) {                   // sizes against each other, offsets as they are
            off = std::max(off, std::fabs(d.proj[i] - o.proj[i]) / std::max(1e-9f, std::max(std::fabs(d.proj[i]), std::fabs(o.proj[i]))));
            if (i < 4) off = std::max(off, std::fabs(d.proj[i + 1] - o.proj[i + 1]));
        }
        ++seen[d.pass];
        anew[d.pass] += off > t.refit;
    }
    for (int i = 0; i < 64; ++i) if (anew[i] * 2 > seen[i]) res.refit |= 1ull << i;      // (one alone may be matched wrongly)
    for (uint64_t had = 0; had != res.refit;) {            // until no other pass has to do with it
        had = res.refit;
        for (int i = 1; i < 64 && i < (int)now.to_texture.size(); ++i)                    // the same picture copied once more
            if (!(drawn >> i & 1) && now.to_texture[(size_t)i]) res.refit |= (res.refit >> (i - 1) & 1) << i;
        for (Draw& d : now.draws) {
            if (!d.ortho || d.pass >= 64) continue;
            if (d.match >= 0 && res.refit >> d.pass & 1) d.match = -1;
            if (d.reads & res.refit && wanted(now, d)) res.refit |= 1ull << d.pass;      // a map made softer in a pass of its own
        }
    }

    // what the frame amounts to
    std::vector<float> motion;
    for (Draw& d : now.draws) {
        if (d.ortho) {
            if (wanted(now, d)) { ++res.ortho; res.ortho_matched += d.match >= 0; }
            continue;
        }
        ++res.solid;
        res.verts += d.verts;
        if (d.match >= 0) motion.push_back(apart(d.eye, old.draws[(size_t)d.match].eye));
    }
    if (!res.solid) { res.skip = SKIP_FLAT; return res; }
    if (!motion.empty()) {
        std::nth_element(motion.begin(), motion.begin() + (ptrdiff_t)(motion.size() / 2), motion.end());
        res.jump = motion[motion.size() / 2];
    }
    if ((float)motion.size() < t.min_match * (float)res.solid) res.skip = SKIP_MATCH;
    if ((res.turn > t.cut_turn && res.jump > t.cut_floor) || res.jump > t.cut_jump ||
        (res.jump > t.cut_floor && res.jump > t.cut_ratio * last_jump + 0.01f)) res.skip = SKIP_CUT;

    for (Draw& d : now.draws) {
        if (d.ortho) continue;
        if (d.match >= 0 && distance(d, old.draws[(size_t)d.match]) > t.far_off) d.match = -1;    // another one after all
        if (d.match >= 0) {
            d.known = res.have_camera;
            d.still = d.known && world(d, old.draws[(size_t)d.match]) < t.still;
            res.verts_matched += d.verts;
            (d.mesh == old.draws[(size_t)d.match].mesh ? res.exact : res.similar)++;
        } else if (res.rigid) {
            d.camera = true;
            ++res.moved_by_camera;
        } else {
            ++res.left;
        }
    }
    return res;
}

// A draw whose vertices the CPU made anew (cloth, particles, a face): those
// halfway between its two sets, written to out one piece after another.
// False if the two are not the same shape in motion; then this frame's stand.
// Particles are quads in a list where one's death moves up the rest: a quad
// that is suddenly elsewhere is another particle, and stays where it is.
inline bool bend(const Draw& d, const Draw& o, uint8_t prim, std::vector<GVtx>& out) {
    if (d.verts != o.verts || d.npieces != o.npieces || !d.vtx || !o.vtx) return false;
    out.resize(d.verts);
    const uint8_t *p = d.vtx, *q = o.vtx;
    size_t at = 0;
    for (uint32_t i = 0; i < d.npieces; ++i) {
        uint32_t n, k;
        std::memcpy(&n, d.counts + 4 * (size_t)i, 4);
        std::memcpy(&k, o.counts + 4 * (size_t)i, 4);
        if (n != k || at + n > d.verts) return false;
        static thread_local std::vector<GVtx> wide;
        const GVtx* old = reinterpret_cast<const GVtx*>(q);
        GVtx* v = &out[at];
        if (d.small) for (uint32_t j = 0; j < n; ++j) vtx_widen(p + (size_t)j * sizeof(SVtx), v[j]);
        else std::memcpy(v, p, (size_t)n * sizeof(GVtx));
        if (o.small) {
            wide.resize(n);
            for (uint32_t j = 0; j < n; ++j) vtx_widen(q + (size_t)j * sizeof(SVtx), wide[j]);
            old = wide.data();
        }
        const uint32_t group = prim <= 0x88 ? 4 : n;             // quads one by one, others whole
        for (uint32_t g = 0; g + group <= n && group; g += group) {
            float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f}, ca[3] = {}, cb[3] = {}, move = 0, size = 0;
            bool same_matrices = true;
            for (uint32_t j = g; j < g + group; ++j) {
                same_matrices &= !std::memcmp(v[j].mtx, old[j].mtx, sizeof v[j].mtx);
                for (int c = 0; c < 3; ++c) {
                    lo[c] = std::min(lo[c], v[j].pos[c]);
                    hi[c] = std::max(hi[c], v[j].pos[c]);
                    ca[c] += v[j].pos[c];
                    cb[c] += old[j].pos[c];
                }
            }
            for (int c = 0; c < 3; ++c) {
                float m = (ca[c] - cb[c]) / (float)group;
                move += m * m;
                size += (hi[c] - lo[c]) * (hi[c] - lo[c]);
            }
            if (!same_matrices || !(move <= size)) continue;     // moved by more than its own size
            for (uint32_t j = g; j < g + group; ++j)
                for (int c = 0; c < 3; ++c) {
                    v[j].pos[c] = (v[j].pos[c] + old[j].pos[c]) * 0.5f;
                    v[j].nrm[c] = (v[j].nrm[c] + old[j].nrm[c]) * 0.5f;
                    v[j].bin[c] = (v[j].bin[c] + old[j].bin[c]) * 0.5f;
                    v[j].tan[c] = (v[j].tan[c] + old[j].tan[c]) * 0.5f;
                }
        }
        p += (size_t)n * (d.small ? sizeof(SVtx) : sizeof(GVtx));
        q += (size_t)n * (o.small ? sizeof(SVtx) : sizeof(GVtx));
        at += n;
    }
    return at == d.verts;
}

// Writes the draw's halfway XF words over xf, telling touched(addr, n) of
// each run; undo() puts back what was there.
struct Undo { std::vector<std::pair<uint32_t, uint32_t>> words; };
template <class T>
void apply(uint32_t* xf, const Draw& d, const Frame& now, const Frame& old, const Result& res, Undo& undo, T touched) {
    undo.words.clear();
    auto put = [&](uint32_t a, const float* v, int n) {
        for (int i = 0; i < n; ++i) {
            undo.words.push_back({a + (uint32_t)i, xf[a + (uint32_t)i]});
            std::memcpy(&xf[a + (uint32_t)i], &v[i], 4);
        }
        touched(a, (uint32_t)n);
    };
    float v[16];
    // A texture looked up from a place as the camera sees it, and the texture is not halved: the camera's half step is taken
    // back first, so that every place of the world finds what it had.
    auto stay = [&](int r) {
        Mat inv;
        if (!res.rigid || !invert(res.half, inv)) return;
        float p[4], q[4];
        std::memcpy(p, &xf[0x500u + (uint32_t)r * 4], sizeof p);
        for (int c = 0; c < 4; ++c) q[c] = p[0] * inv.m[0][c] + p[1] * inv.m[1][c] + p[2] * inv.m[2][c] + (c == 3 ? p[3] : 0.0f);
        for (float x : q) if (!std::isfinite(x)) return;
        put(0x500u + (uint32_t)r * 4, q, 4);
    };
    if (d.match >= 0) {
        const Draw& o = old.draws[(size_t)d.match];
        const float *a = &now.pool[d.at], *b = &old.pool[o.at];
        auto half = [&](uint32_t addr, int n, bool scrolls) {
            bool same = !std::memcmp(a, b, 4u * (size_t)n), ok = true;
            for (int i = 0; i < n; ++i) { v[i] = (a[i] + b[i]) * 0.5f; ok &= std::isfinite(v[i]); }
            // a scrolling texture comes round: from 0.98 to 0.01 is not back to the middle
            if (scrolls && n == 4 && std::fabs(a[3] - b[3]) > 0.4f) ok = false;
            if (!same && ok) put(addr, v, n);
            a += n;
            b += n;
        };
        const bool cam = res.rigid && !d.ortho;            // those seen by the camera: below
        const bool looked_up = !(res.refit & d.reads);     // its textures' matrices may be halved
        uint64_t seen = 0, place = 0;
        uint32_t nseen = 0;
        each_bit(d.mats, [&](int m) { place |= 7ull << m; });
        if (cam) each_bit(d.mats, [&](int m) { seen |= 7ull << m; nseen |= 7u << (m & 31); });
        each_bit(d.rows, [&](int r) {
            if (seen >> r & 1 || (!looked_up && !(place >> r & 1))) { a += 4; b += 4; }
            else half((uint32_t)r * 4, 4, d.wrap >> r & 1);
        });
        const float *na = a, *nb = b;                      // the normal rows
        each_bit(d.nrows, [&](int r) {
            if (nseen >> r & 1) { a += 3; b += 3; }
            else half(0x400u + (uint32_t)r * 3, 3, false);
        });
        if (cam) each_bit(d.mats, [&](int m) {
            Mat x = matrix_of(now, d, m), y = mul(res.back, matrix_of(old, o, m));
            for (int r = 0; r < 3; ++r) for (int c = 0; c < 4; ++c) x.m[r][c] = (x.m[r][c] + y.m[r][c]) * 0.5f;
            x = mul(res.half, x);
            for (int r = 0; r < 3 && m + r < 64; ++r) put((uint32_t)(m + r) * 4, x.m[r], 4);
            // its normals: the same turns
            Mat p{}, q{};
            for (int r = 0; r < 3; ++r) {
                int k = (m & 31) + r;
                if (k > 31 || !(d.nrows >> k & 1)) return;
                int before = __builtin_popcount(d.nrows & ((1u << k) - 1));
                std::memcpy(p.m[r], na + before * 3, 12);
                std::memcpy(q.m[r], nb + before * 3, 12);
            }
            q = mul(res.back, q);
            for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) p.m[r][c] = (p.m[r][c] + q.m[r][c]) * 0.5f;
            p = mul(res.half, p);
            for (int r = 0; r < 3; ++r) put(0x400u + (uint32_t)((m & 31) + r) * 3, p.m[r], 3);
        });
        each_bit(d.post, [&](int r) {
            // (one that is what it was belongs to the screen, not to the world)
            if (!looked_up) { if (cam && d.seen_post >> r & 1 && std::memcmp(a, b, 16)) stay(r); a += 4; b += 4; }
            else half(0x500u + (uint32_t)r * 4, 4, false);
        });
        each_bit(d.lights, [&](int l) {
            // words 4-15: attenuation, place, direction; the colour (3) is packed bytes
            for (int i = 4; i < 16; ++i) v[i] = (a[i] + b[i]) * 0.5f;
            if (cam) {                                     // place and direction are the camera's too
                float p[3], q[3];
                mul(res.back, b + 10, p);
                for (int i = 0; i < 3; ++i) p[i] = (p[i] + a[10 + i]) * 0.5f;
                mul(res.half, p, v + 10);
                Mat turn = res.back;
                for (int i = 0; i < 3; ++i) turn.m[i][3] = 0;
                mul(turn, b + 13, q);
                for (int i = 0; i < 3; ++i) q[i] = (q[i] + a[13 + i]) * 0.5f;
                turn = res.half;
                for (int i = 0; i < 3; ++i) turn.m[i][3] = 0;
                mul(turn, q, v + 13);
            }
            if (std::memcmp(a + 4, b + 4, 48)) put(0x604u + (uint32_t)l * 16, v + 4, 12);
            a += 16;
            b += 16;
        });
        if (d.ortho == o.ortho && std::memcmp(d.proj, o.proj, sizeof d.proj)) {
            for (int i = 0; i < 6; ++i) v[i] = (d.proj[i] + o.proj[i]) * 0.5f;
            put(0x1020, v, 6);
        }
    } else if (d.camera) {
        const Mat& h = res.half;
        each_bit(d.mats, [&](int m) {
            Mat k = mul(h, matrix_of(now, d, m));
            for (int r = 0; r < 3 && m + r < 64; ++r) put((uint32_t)(m + r) * 4, k.m[r], 4);
            uint32_t n = 0x400u + ((uint32_t)m & 31) * 3;
            float in[9], out[9];
            std::memcpy(in, &xf[n], sizeof in);
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 3; ++c) out[r * 3 + c] = h.m[r][0] * in[c] + h.m[r][1] * in[3 + c] + h.m[r][2] * in[6 + c];
            put(n, out, 9);
        });
        if (!(d.reads & res.scenes)) each_bit(d.seen_post, stay);
    }
}
template <class T> void undo(uint32_t* xf, const Undo& u, T touched) {
    for (size_t i = u.words.size(); i-- > 0;) {
        xf[u.words[i].first] = u.words[i].second;
        touched(u.words[i].first, 1u);
    }
}

}  // namespace ib
