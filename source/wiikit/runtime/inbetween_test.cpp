// Checks inbetween.h alone: made-up frames whose halfway picture is known.
//     clang++ -std=c++20 -O1 inbetween_test.cpp -o inbetween_test && ./inbetween_test
#include "inbetween.h"
#include <cstdio>
#include <string>

using namespace ib;
static int failed = 0;
#define CHECK(x, ...) do { if (!(x)) { ++failed; std::printf("FAILED %s:%d %s  ", __FILE__, __LINE__, #x); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static Mat view(float yaw, float x, float z) {              // a camera at (x, 0, z), turned by yaw
    float c = std::cos(yaw), s = std::sin(yaw);
    Mat m{{{c, 0, s, 0}, {0, 1, 0, 0}, {-s, 0, c, 0}}};
    float p[3] = {-x, 0, -z}, o[3];
    mul(m, p, o);
    for (int r = 0; r < 3; ++r) m.m[r][3] = o[r];
    return m;
}
static Mat at(float x, float y, float z) { return Mat{{{1, 0, 0, x}, {0, 1, 0, y}, {0, 0, 1, z}}}; }

static uint32_t xf[0x1058];
static void add(Frame& f, uint64_t mesh, uint64_t shape, const Mat& m, bool ortho = false, uint16_t pass = 0) {
    std::memcpy(&xf[0], m.m, 48);
    float n[9] = {m.m[0][0], m.m[0][1], m.m[0][2], m.m[1][0], m.m[1][1], m.m[1][2], m.m[2][0], m.m[2][1], m.m[2][2]};
    std::memcpy(&xf[0x400], n, 36);
    Draw d;
    d.mesh = mesh; d.shape = shape; d.mats = 1; d.rows = 7; d.nrows = 7; d.verts = 100; d.ortho = ortho; d.pass = pass;
    float o[3] = {0, 0, 0};
    mul(m, o, d.eye);
    capture(f, d, xf);
    f.draws.push_back(d);
}
static Mat halfway(const Frame& now, const Frame& old, const Result& r, int i) {
    Undo u;
    Mat m;
    static uint32_t before[0x1058];
    // the renderer's XF memory holds this frame's words when a draw is patched
    const Draw& d = now.draws[(size_t)i];
    std::memcpy(&xf[0], &now.pool[d.at], 48);
    std::memcpy(&xf[0x400], &now.pool[d.at + 12], 36);
    std::memcpy(before, xf, sizeof xf);
    apply(xf, d, now, old, r, u, [](uint32_t, uint32_t) {});
    std::memcpy(m.m, &xf[0], 48);
    undo(xf, u, [](uint32_t, uint32_t) {});
    CHECK(!std::memcmp(before, xf, sizeof xf), "undo leaves something behind, draw %d", i);
    return m;
}
// a scene of twenty props, one repeated five times
static Frame scene(const Mat& v, float walker, bool door, bool extra, int skip_copy = -1) {
    Frame f;
    for (int i = 0; i < 20; ++i) add(f, 1000 + (uint64_t)i, 1, mul(v, at((float)i * 3 - 30, 0, -20 - (float)(i % 5) * 7)));
    for (int i = 0; i < 5; ++i) if (i != skip_copy) add(f, 7, 2, mul(v, at((float)i * 4 - 8, 1, -15)));
    add(f, 500, 3, mul(v, at(walker, 0, -10)));
    if (door) add(f, 600, 4, mul(v, at(2, 0, -9)));
    if (extra) add(f, 601, 5, mul(v, at(-3, 0, -12)));
    add(f, 900, 6, at(walker * 10, 5, 0), true);            // the HUD
    f.to_texture = {false};
    return f;
}

int main() {
    // a turning, walking camera and a walker: every prop halfway, on screen
    Mat v0 = view(0.00f, 0, 0), v1 = view(0.08f, 0.3f, -0.4f);
    Frame a = scene(v0, 0, true, false), b = scene(v1, 0.5f, true, false);
    Result r = match(b, a, 0.05f);
    CHECK(r.skip == DRAWN, "skip %d turn %g jump %g", r.skip, r.turn, r.jump);
    CHECK(r.have_camera && std::fabs(r.turn - 0.08f) < 0.002f, "turn %g", r.turn);
    CHECK(r.exact == r.solid && r.solid == 27, "%d of %d", r.exact, r.solid);
    Frame true_mid = scene(view(0.04f, 0.15f, -0.2f), 0.25f, true, true);    // the walker (25) halfway too
    for (int i = 0; i < 27; ++i) {
        Mat h = halfway(b, a, r, i);
        for (int k = 0; k < 3; ++k) {
            float want = true_mid.draws[(size_t)i].eye[k];
            CHECK(std::fabs(h.m[k][3] - want) < 1e-4f, "draw %d axis %d: %g, not %g", i, k, h.m[k][3], want);
        }
        for (int k = 0; k < 9; ++k) {                       // the turn, matrix and normals
            float want = true_mid.pool[true_mid.draws[(size_t)i].at + (size_t)(k / 3 * 4 + k % 3)];
            CHECK(std::fabs(h.m[k / 3][k % 3] - want) < 1e-5f, "draw %d turn %d", i, k);
        }
    }
    // a pure turn: the halfway picture is that of the camera halfway round
    Frame c = scene(view(0.10f, 0, 0), 0, true, false);
    r = match(c, a, 0.08f);
    Frame mid = scene(view(0.05f, 0, 0), 0, true, false);
    for (int i = 0; i < 25; ++i) {
        Mat h = halfway(c, a, r, i);
        float p[3] = {0.7f, 1.1f, -0.4f}, q[3], w[3];
        mul(h, p, q);
        mul(matrix_of(mid, mid.draws[(size_t)i], 0), p, w);
        CHECK(std::fabs(q[0] / q[2] - w[0] / w[2]) < 1e-5f && std::fabs(q[1] / q[2] - w[1] / w[2]) < 1e-5f, "draw %d off the true picture", i);
    }
    // a still scene with a man of twelve parts who turns fast: his turn is
    // not the camera's
    Mat still = view(0.0004f, 0, 0);
    Frame m0 = scene(v0, 0, true, false), m1 = scene(still, 0, true, false);
    for (int i = 0; i < 12; ++i) {
        add(m0, 3000 + (uint64_t)i, 9, mul(v0, mul(at(0, 0, -20), view(0.0f, 0, 0))));
        add(m1, 3000 + (uint64_t)i, 9, mul(still, mul(at(0, 0, -20), view(0.5f, 0, 0))));
    }
    r = match(m1, m0, 0.001f);
    CHECK(r.skip == DRAWN && r.turn < 0.001f, "skip %d turn %g", r.skip, r.turn);
    // the same with ninety parts, near and all round the middle of the picture:
    // more than the place has, and still not the camera
    for (float yaw : {0.0004f, 0.05f}) {
        Mat cam = view(yaw, yaw, 0);
        Frame n0 = scene(v0, 0, true, false), n1 = scene(cam, 0, true, false);
        for (int i = 0; i < 90; ++i) {
            Mat part = at((float)(i % 5) * 0.2f - 0.4f, (float)(i / 5) * 0.1f - 0.9f, (float)(i % 3) * 0.1f);
            add(n0, 3000 + (uint64_t)i, 9, mul(v0, mul(at(0, 0, -5), part)));
            add(n1, 3000 + (uint64_t)i, 9, mul(cam, mul(mul(at(0, 0, -5), view(0.5f, 0, 0)), part)));
        }
        r = match(n1, n0, yaw);
        CHECK(r.skip == DRAWN && r.have_camera && std::fabs(r.turn - yaw) < 0.001f, "camera %g: skip %d turn %g", yaw, r.skip, r.turn);
    }
    // vertices made anew: halfway; a quad that is another particle: as it is
    {
        std::vector<uint8_t> ra(4 + 8 * sizeof(GVtx)), rb(ra.size());
        uint32_t n = 8;
        std::memcpy(ra.data(), &n, 4);
        std::memcpy(rb.data(), &n, 4);
        for (int j = 0; j < 8; ++j) {
            GVtx g{};
            g.pos[0] = (float)(j % 4 == 1 || j % 4 == 2); g.pos[1] = (float)(j % 4 > 1);
            std::memcpy(&ra[4 + (size_t)j * sizeof g], &g, sizeof g);
            g.pos[0] += j < 4 ? 0.4f : 30.0f;
            std::memcpy(&rb[4 + (size_t)j * sizeof g], &g, sizeof g);
        }
        Draw da, db;
        da.verts = db.verts = 8; da.npieces = db.npieces = 1; da.counts = ra.data(); db.counts = rb.data(); da.vtx = ra.data() + 4; db.vtx = rb.data() + 4;
        std::vector<GVtx> out;
        CHECK(bend(db, da, 0x80, out) && std::fabs(out[0].pos[0] - 0.2f) < 1e-6f && std::fabs(out[4].pos[0] - 30.0f) < 1e-6f,
              "quads at %g and %g", out[0].pos[0], out[4].pos[0]);
        db.verts = 4;
        CHECK(!bend(db, da, 0x80, out), "different counts were blended");
    }
    // the HUD is not touched
    int hud = (int)b.draws.size() - 1;
    r = match(b, a, 0.05f);
    CHECK(b.draws[(size_t)hud].match < 0 && !b.draws[(size_t)hud].camera, "the HUD was matched");
    CHECK(!std::memcmp(halfway(b, a, r, hud).m, &b.pool[b.draws[(size_t)hud].at], 48), "the HUD moved");
    // ... but the same draw into a texture (a shadow map) moves
    a.to_texture = b.to_texture = {true};
    r = match(b, a, 0.05f);
    CHECK(b.draws[(size_t)hud].match == hud && r.ortho_matched == 1, "a shadow map's draw was left alone");
    a.to_texture = b.to_texture = {false};
    // one of five copies goes out of view: the others do not swap places
    Frame e = scene(v1, 0.5f, true, false, 1);
    r = match(e, a, 0.05f);
    for (int i = 20; i < 24; ++i) CHECK(e.draws[(size_t)i].match == (i == 20 ? 20 : i + 1), "copy %d took %d", i, e.draws[(size_t)i].match);
    // one copy goes out of view as another comes in, the numbers the same (a
    // hall's pillars in a turn): the newcomer is not the one that left, moving
    for (int gone = 0; gone < 5; ++gone)
        for (int come = 0; come < 5; ++come) {
            if (gone == come) continue;
            Frame before = scene(v0, 0, true, false, come), was = scene(v0, 0.25f, true, false, come), is = scene(v1, 0.5f, true, false, gone);
            match(was, before, 0.05f);
            Result q = match(is, was, 0.05f);
            for (int i = 0; i < 4; ++i) {
                const int copy = i + (i >= gone), there = copy - (copy > come), got = is.draws[(size_t)(20 + i)].match;
                CHECK(got == (copy == come ? -1 : 20 + there), "copy %d out, %d in: copy %d took %d", gone, come, copy, got);
                if (copy != come) continue;
                Mat h = halfway(is, was, q, 20 + i);
                for (int k = 0; k < 3; ++k) CHECK(std::fabs(h.m[k][3] - true_mid.draws[(size_t)(20 + copy)].eye[k]) < 1e-4f, "the newcomer stands elsewhere, axis %d", k);
            }
            CHECK(is.draws[24].match == 24, "the walker was let go");
        }
    // something new comes in: it moves with the camera
    Frame g = scene(v1, 0.5f, true, true);
    r = match(g, a, 0.05f);
    int extra = (int)g.draws.size() - 2;
    CHECK(r.moved_by_camera == 1 && g.draws[(size_t)extra].camera, "%d moved by the camera", r.moved_by_camera);
    Mat h = halfway(g, a, r, extra);
    for (int k = 0; k < 3; ++k) CHECK(std::fabs(h.m[k][3] - true_mid.draws[27].eye[k]) < 1e-4f, "newcomer axis %d", k);
    // cuts: another place, another scene; a fast pan is not one
    Frame cut = scene(view(1.2f, 5, 3), 0.5f, true, false);
    CHECK(match(cut, a, 0.05f).skip == SKIP_CUT, "a cut went unseen");
    Frame small = scene(view(0.15f, 0, 0), 0, true, false);
    CHECK(match(small, a, 0.002f).skip == SKIP_CUT, "a small cut out of a still picture went unseen");
    CHECK(match(small, a, 0.12f).skip == DRAWN, "a fast pan was taken for a cut");
    Frame other;
    for (int i = 0; i < 20; ++i) add(other, 5000 + (uint64_t)i, 77, mul(v0, at((float)i, 0, -9)));
    other.to_texture = {false};
    CHECK(match(other, a, 0.05f).skip == SKIP_MATCH, "another scene went unseen");
    Frame flat;
    add(flat, 1, 1, at(0, 0, 0), true);
    flat.to_texture = {false};
    CHECK(match(flat, flat, 0).skip == SKIP_FLAT, "a 2D picture was drawn twice");
    // a scrolling texture that comes round keeps its new place
    Frame s0, s1;
    Mat t0 = at(0.98f, 0, 0), t1 = at(0.01f, 0, 0);
    add(s0, 1, 1, t0); add(s1, 1, 1, t1);
    s0.draws[0].wrap = s1.draws[0].wrap = 7;
    s0.to_texture = s1.to_texture = {false};
    s1.draws[0].match = 0;
    CHECK(halfway(s1, s0, Result{}, 0).m[0][3] == 0.01f, "a texture ran backwards");
    // seven rings of one mesh about one middle, each turned its own way, all spinning on, drawn in another order: each stays itself
    auto rings = [&](const Mat& v, float spin, int first) {
        Frame f = scene(v, 0.5f, true, false);
        for (int i = 0; i < 7; ++i) {
            const int k = (i + first) % 7;
            const float turn = (float)k * 0.9f + spin, c = std::cos(turn), s = std::sin(turn);
            add(f, 4242, 42, mul(v, Mat{{{c, -s, 0, 0}, {s, c, 0, 1}, {0, 0, 1, -12}}}));
        }
        return f;
    };
    for (int shift = 0; shift < 7; ++shift) {
        Frame r0 = rings(v0, 0, 0), r1 = rings(v1, 0.1f, shift);
        match(r1, r0, 0.05f);
        for (int i = 0; i < 7; ++i) {
            const int got = r1.draws[(size_t)(28 + i)].match, want = 28 + (i + shift) % 7;        // (after the scene's 28)
            CHECK(got == want, "order %d: ring %d took %d, not %d", shift, i, got, want);
        }
    }
    // they stood still, and all start to turn at once, as many as before: as they come
    for (float spin : {0.1f, 0.24f, 0.45f}) {
        Frame r9 = rings(v0, 0, 0), r0 = rings(v0, 0, 0), r1 = rings(v1, spin, 0);
        match(r0, r9, 0.05f);
        match(r1, r0, 0.05f);
        for (int i = 28; i < 35; ++i) CHECK(r1.draws[(size_t)i].match == i, "start by %g: ring %d took %d", spin, i - 28, r1.draws[(size_t)i].match);
    }
    // a shadow looked up from the place the camera sees: the map stays, so the lookup takes the camera's half step back
    {
        Frame o = scene(v0, 0, true, false), n = scene(v1, 0, true, false);
        Result q = match(n, o, 0.05f);
        q.refit = 2;
        Draw& d = n.draws[0];
        d.reads = 2; d.post = d.seen_post = 1;
        Mat inv, h;
        CHECK(invert(v1, inv) && q.rigid, "no camera");
        const float light[4] = {0.3f, 0.1f, -0.2f, 0.5f};  // a row that takes the world to the map
        float row[4], got[4];
        auto row_of = [&](const Mat& view) {               // as the game makes it anew for each frame's camera
            invert(view, inv);
            for (int c = 0; c < 4; ++c) row[c] = light[0] * inv.m[0][c] + light[1] * inv.m[1][c] + light[2] * inv.m[2][c] + (c == 3 ? light[3] : 0);
            std::memcpy(&xf[0x500], row, 16);
        };
        row_of(v1);
        auto look = [](const float* p, const float* e) { return p[0] * e[0] + p[1] * e[1] + p[2] * e[2] + p[3]; };
        const float want = look(row, d.eye);
        n.pool.clear(); o.pool.clear();                    // their matrices once more, with the row
        const int m = __builtin_ctzll(d.mats);
        for (Frame* f : {&n, &o}) {
            Draw& e = f->draws[0];
            const Mat p = mul(f == &n ? v1 : v0, mul([&] { Mat i2; invert(v1, i2); return i2; }(), at(d.eye[0], d.eye[1], d.eye[2])));
            std::memcpy(&xf[m * 4], p.m, 48);
            e.post = 1;
            row_of(f == &n ? v1 : v0);
            capture(*f, e, xf);
        }
        row_of(v1);
        d.match = 0;
        Undo u;
        apply(xf, d, n, o, q, u, [](uint32_t, uint32_t) {});
        std::memcpy(h.m, &xf[m * 4], 48);
        std::memcpy(got, &xf[0x500], 16);
        const float eye[3] = {h.m[0][3], h.m[1][3], h.m[2][3]};
        undo(xf, u, [](uint32_t, uint32_t) {});
        CHECK(std::fabs(eye[0] - d.eye[0]) + std::fabs(eye[2] - d.eye[2]) > 1e-3f, "it was not moved");
        CHECK(std::fabs(look(got, eye) - want) < 1e-4f, "the shadow moved from %g to %g", want, look(got, eye));
    }
    // a shadow map fitted anew between two frames: it is drawn, and looked up, as this frame has it
    auto shadowed = [&](float size, float u) {
        Frame f = scene(v1, 0.5f, true, false);
        for (int i = 0; i < 3; ++i) {
            add(f, 8000 + (uint64_t)i, 80, at((float)i + size, 0, 0), true, 1);
            const float p[6] = {size, 0, size, 0, -1, 0};
            std::memcpy(f.draws.back().proj, p, sizeof p);
        }
        // the ground under it: its own matrix, and at row 30 the one it finds the shadow by
        const Mat look = at(u, 0, 0), place = mul(v1, at(0, -1, -12));
        std::memcpy(&xf[120], look.m, 48);
        std::memcpy(&xf[0], place.m, 48);
        Draw d;
        d.mesh = 8100; d.shape = 81; d.mats = 1; d.rows = 7 | 7ull << 30; d.nrows = 7; d.verts = 100; d.pass = 2; d.reads = 2;
        const float o[3] = {0, 0, 0};
        mul(place, o, d.eye);
        capture(f, d, xf);
        f.draws.push_back(d);
        f.to_texture = {false, true, false};
        return f;
    };
    for (bool anew : {false, true}) {
        Frame o = shadowed(1.0f, 0.2f), n = shadowed(anew ? 2.0f : 1.0f, anew ? 1.6f : 0.4f);
        Result q = match(n, o, 0.05f);
        const int ground = (int)n.draws.size() - 1;
        CHECK(q.refit == (anew ? 2u : 0u), "refit %llu", (unsigned long long)q.refit);
        for (int i = 1; i <= 3; ++i) CHECK((n.draws[(size_t)(ground - i)].match < 0) == anew, "the map's draw %d: %d", i, n.draws[(size_t)(ground - i)].match);
        CHECK(n.draws[(size_t)ground].match == ground, "the ground took %d", n.draws[(size_t)ground].match);
        Undo u;
        float got;
        const float now_u = anew ? 1.6f : 0.4f;
        std::memcpy(&xf[123], &now_u, 4);
        apply(xf, n.draws[(size_t)ground], n, o, q, u, [](uint32_t, uint32_t) {});
        std::memcpy(&got, &xf[123], 4);
        undo(xf, u, [](uint32_t, uint32_t) {});
        CHECK(std::fabs(got - (anew ? 1.6f : 0.3f)) < 1e-6f, "the shadow is looked up at %g", got);
        // with no camera known the ground's own matrix is halved as ever, whatever its shadow does
        Draw moved = n.draws[(size_t)ground];
        o.pool[o.draws[(size_t)ground].at + 3] = n.pool[moved.at + 3] - 2;
        q.rigid = false;
        CHECK(std::fabs(halfway(n, o, q, ground).m[0][3] - (n.pool[moved.at + 3] - 1)) < 1e-5f, "the ground was left behind");
    }
    // out of rest at once: a figure's arm (two bones) goes on halfway; a pillar (one matrix) that is suddenly beside its place is
    // another one; and an arm too far off is not followed either
    auto figure = [&](const Mat& v, float x, int bones) {
        Frame f = scene(v, 0.5f, true, false);
        const Mat place = mul(v, at(x, 0, -15));
        std::memcpy(&xf[12], place.m, 48);                 // the second bone, at row 3
        add(f, 8200, 82, place);
        if (bones == 2) {
            Draw d = f.draws.back();
            f.draws.pop_back();
            d.mats = 1 | 1ull << 3; d.rows = 63; d.nrows = 63;
            capture(f, d, xf);
            f.draws.push_back(d);
        }
        return f;
    };
    for (int bones : {1, 2})
        for (float step : {0.5f, 4.0f}) {
            Frame x = figure(v1, 1, bones), y = figure(v1, 1, bones), z = figure(v1, 1 + step, bones);
            match(y, x, 0.05f);
            Result q = match(z, y, 0.05f);
            const int last = (int)z.draws.size() - 1;
            CHECK(q.have_camera && y.draws[(size_t)last].still, "it did not stand still");
            CHECK((z.draws[(size_t)last].match == last) == (bones == 2 && step < 1), "bones %d, step %g: pair %d", bones, step, z.draws[(size_t)last].match);
        }
    // one that starts at once with a long step: let go for that picture, joined from the next on while it goes on so, whether
    // the camera moves or not; one that only leaps (another one in its place) is never joined, nor one that leaps to and fro
    for (float pan : {0.0f, 0.03f}) for (float step : {0.12f, 0.2f, 0.3f}) for (int how = 0; how < 3; ++how) {
        std::vector<Frame> f;
        for (int k = 0; k < 9; ++k) {
            const float a = k < 3 ? 0 : how == 0 ? step * (float)(k - 2) : how == 1 ? step : k & 1 ? step : 0;
            Mat v = view(pan * (float)k, 0.05f * (float)k * (pan > 0), 0);
            Frame g = scene(v, 0, false, false);
            add(g, 700, 8, mul(v, at(10 * std::sin(a), 0, -10 * std::cos(a))));
            f.push_back(g);
        }
        for (int k = 1; k < 9; ++k) {
            Result q = match(f[(size_t)k], f[(size_t)k - 1], 0.05f);
            const int last = (int)f[(size_t)k].draws.size() - 1;
            const bool want = k < 3 || (how == 0 ? k > 3 : how == 1 && k > 3);
            CHECK(q.skip == DRAWN && (f[(size_t)k].draws[(size_t)last].match == last) == want, "pan %g step %g way %d picture %d: %d", pan, step, how, k, f[(size_t)k].draws[(size_t)last].match);
            if (how == 0 && k > 3 && pan == 0) {
                const Mat h = halfway(f[(size_t)k], f[(size_t)k - 1], q, last);
                const float x = (f[(size_t)k].draws[(size_t)last].eye[0] + f[(size_t)k - 1].draws[(size_t)last].eye[0]) / 2;
                CHECK(std::fabs(h.m[0][3] - x) < 1e-3f, "not halfway: %g, not %g", h.m[0][3], x);
            }
        }
    }
    // one of a kind in each picture, but another one each time (pillars passing by as the camera turns, the game drawing only one):
    // the step from one to the next is always the same, and yet none of them moves
    for (float gap : {0.12f, 0.2f}) {
        std::vector<Frame> f;
        for (int k = 0; k < 9; ++k) {
            Mat v = view(gap * (float)k, 0, 0);
            Frame g = scene(v, 0, false, false);
            for (int n = 0; n < 2; ++n) add(g, 700, 8, mul(v, at(10 * std::sin(gap * (float)(k + n)), 0, -10 * std::cos(gap * (float)(k + n)))));       // two stand there, one is new each time
            f.push_back(g);
        }
        for (int k = 1; k < 9; ++k) {
            Result q = match(f[(size_t)k], f[(size_t)k - 1], 0.05f);
            const int last = (int)f[(size_t)k].draws.size() - 1;
            CHECK(f[(size_t)k].draws[(size_t)last - 1].match == last && q.running == 0, "gap %g picture %d: the one that stands is joined with %d, running %d", gap, k, f[(size_t)k].draws[(size_t)last - 1].match, q.running);
            CHECK(f[(size_t)k].draws[(size_t)last].match < 0, "gap %g picture %d: the new one is joined with %d", gap, k, f[(size_t)k].draws[(size_t)last].match);
        }
    }
    // an arm that moves already, and its hand that starts at once with a long step the same way: it goes along. One far off, or going another way, does not
    for (int kind : {0, 1, 2}) {                           // 0 beside, the same way; 1 far off; 2 beside, the other way
        std::vector<Frame> f;
        for (int k = 0; k < 5; ++k) {
            Mat v = view(0, 0, 0);
            Frame g = scene(v, 0, false, false);
            const float arm = 0.6f * (float)k, hand = k < 4 ? 0 : kind == 2 ? -0.75f : 0.75f;
            add(g, 800, 8, mul(v, at(arm - 2, 0, -5)));
            add(g, 801, 8, mul(v, at(0.3f + hand + (kind == 1 ? 9.0f : 0), 0, -5)));
            f.push_back(g);
        }
        Result q;
        for (size_t k = 1; k < 5; ++k) q = match(f[k], f[k - 1], 0.05f);
        const int last = (int)f[4].draws.size() - 1;
        CHECK(f[4].draws[(size_t)last - 1].match == last - 1, "kind %d: the arm is joined with %d", kind, f[4].draws[(size_t)last - 1].match);
        CHECK((f[4].draws[(size_t)last].match == last) == (kind == 0), "kind %d: the hand is joined with %d, along %d", kind, f[4].draws[(size_t)last].match, q.along);
    }
    std::printf(failed ? "%d checks failed\n" : "inbetween: all checks passed\n", failed);
    return failed != 0;
}
