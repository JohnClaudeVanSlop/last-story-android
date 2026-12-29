// wiikit runtime — GX state to GLSL: XF (transform, lighting, texgen) to a
// vertex shader, BP (TEV, indirect textures, alpha test) to a fragment shader.
//
// One program per configuration, cached by the renderer under the key built
// here from the registers that change the code. What is only data (matrices,
// light parameters, colours, texture sizes) is read at run time: the vertex
// shader reads the whole of XF memory from a uniform block, the fragment
// shader gets a uniform block (video.cpp, PSUniforms).
//
// The TEV works on integers as the hardware does (after Dolphin): inputs A,
// B, C are 8-bit, D and the registers signed 11-bit; the lerp is
// (A * (256 - C) + B * C) >> 8 with C widened to 0..256; results clamp to
// 0..255 or to -1024..1023. Texture coordinates are fixed point with 7
// fractional bits in texel units, which is what indirect texturing works on.
#include "video.h"
#include <cstdarg>
#include <cstdlib>
#include <cstdio>
#include <string>

namespace {

void w(std::string& s, const char* f, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(buf, sizeof buf, f, ap);
    va_end(ap);
    s += buf;
}

// ---- vertex shader ----------------------------------------------------------------------------
const char* VS_HEAD = R"(#version 450 core
// a uniform block, not a storage buffer: the renderer rewrites it between
// draws, and drivers stream uniform updates without waiting for the GPU
layout(std140, binding = 0) uniform XFMem { uvec4 xf4[0x416]; };
uint XU(uint a) { return xf4[a >> 2][a & 3u]; }
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_nrm;
layout(location = 2) in vec3 a_bin;
layout(location = 3) in vec3 a_tan;
layout(location = 4) in vec4 a_col0;
layout(location = 5) in vec4 a_col1;
layout(location = 6) in vec4 a_tc01;
layout(location = 7) in vec4 a_tc23;
layout(location = 8) in vec4 a_tc45;
layout(location = 9) in vec4 a_tc67;
layout(location = 10) in uvec4 a_mtx0;
layout(location = 11) in uvec4 a_mtx1;
layout(location = 12) in uvec4 a_mtx2;
out vec4 v_col0;
out vec4 v_col1;
out vec3 v_tc[8];
float X(uint a) { return uintBitsToFloat(XU(a)); }
vec4 R(uint a) { return vec4(X(a), X(a + 1u), X(a + 2u), X(a + 3u)); }
vec3 R3(uint a) { return vec3(X(a), X(a + 1u), X(a + 2u)); }
vec4 C(uint a) {
    uint c = XU(a);
    return vec4(float(c >> 24), float((c >> 16) & 255u), float((c >> 8) & 255u), float(c & 255u)) / 255.0;
}
// light i (XF 0x600 + 16 i): colour at +3, cos attenuation +4, distance
// attenuation +7, position +10, direction +13
vec4 light(uint i, uint attn_fn, uint diff_fn, vec3 pos, vec3 nrm) {
    uint L = 0x600u + i * 16u;
    vec3 lpos = R3(L + 10u), ldir = R3(L + 13u), cosatt = R3(L + 4u), distatt = R3(L + 7u);
    vec3 t = lpos - pos;
    vec3 ld = dot(t, t) > 0.0 ? normalize(t) : nrm;
    float attn = 1.0;
    if (attn_fn == 3u) {                                  // spot
        float d2 = dot(t, t), d = sqrt(d2);
        attn = max(0.0, dot(ld, ldir));
        attn = max(0.0, cosatt.x + cosatt.y * attn + cosatt.z * attn * attn) / dot(distatt, vec3(1.0, d, d2));
    } else if (attn_fn == 1u) {                           // specular
        attn = dot(nrm, ld) >= 0.0 ? max(0.0, dot(nrm, ldir)) : 0.0;
        vec3 da = diff_fn == 0u ? distatt : normalize(distatt);
        attn = max(0.0, dot(cosatt, vec3(1.0, attn, attn * attn))) / dot(da, vec3(1.0, attn, attn * attn));
    }
    float df = diff_fn == 0u ? 1.0 : diff_fn == 1u ? dot(ld, nrm) : max(0.0, dot(ld, nrm));
    return attn * df * C(L + 3u);
}
void main() {
    vec4 p = vec4(a_pos, 1.0);
    uint pm = a_mtx0.x * 4u;
    vec3 pos = vec3(dot(R(pm), p), dot(R(pm + 4u), p), dot(R(pm + 8u), p));
    uint nm = 0x400u + (a_mtx0.x & 31u) * 3u;
    vec3 nrm = vec3(dot(R3(nm), a_nrm), dot(R3(nm + 3u), a_nrm), dot(R3(nm + 6u), a_nrm));
    if (dot(nrm, nrm) > 0.0) nrm = normalize(nrm);
    vec4 clip;
    float p0 = X(0x1020u), p1 = X(0x1021u), p2 = X(0x1022u), p3 = X(0x1023u), p4 = X(0x1024u), p5 = X(0x1025u);
    if (XU(0x1026u) == 0u) clip = vec4(p0 * pos.x + p1 * pos.z, p2 * pos.y + p3 * pos.z, p4 * pos.z + p5, -pos.z);
    else clip = vec4(p0 * pos.x + p1, p2 * pos.y + p3, p4 * pos.z + p5, 1.0);
    // GX clip z runs from -w (near) to 0 (far); the viewport maps it to
    // farZ + zRange * z / w, in units of 2^24
    clip.z = clip.w * (X(0x101Fu) / 16777216.0) + clip.z * (X(0x101Cu) / 16777216.0);
    // the EFB is stored top row first: a negative viewport height (the usual
    // one) means no flip here
    if (X(0x101Au) < 0.0) clip.x = -clip.x;
    if (X(0x101Bu) < 0.0) clip.y = -clip.y;
    gl_Position = clip;
)";

void vs_channel(std::string& s, const uint32_t* xf, int j) {
    uint32_t cc = xf[0x100E + j], ac = xf[0x1010 + j];
    w(s, "    {\n        vec4 vc = a_col%d, mreg = C(0x%Xu), areg = C(0x%Xu);\n", j, 0x100C + j, 0x100A + j);
    w(s, "        vec4 mat = vec4(%s.rgb, %s.a);\n", (cc & 1) ? "vc" : "mreg", (ac & 1) ? "vc" : "mreg");
    const char* part[2] = {"rgb", "a"};
    uint32_t ctl[2] = {cc, ac};
    for (int k = 0; k < 2; ++k) {
        uint32_t c = ctl[k];
        if (!(c >> 1 & 1)) continue;                              // no lighting: the material
        uint32_t mask = (c >> 2 & 15) | (c >> 11 & 15) << 4, diff = c >> 7 & 3, attn = c >> 9 & 3;
        w(s, "        {\n        vec4 lacc = %s;\n", (c >> 6 & 1) ? "vc" : "areg");
        for (int i = 0; i < 8; ++i)
            if (mask >> i & 1) w(s, "        lacc += light(%du, %uu, %uu, pos, nrm);\n", i, attn, diff);
        w(s, "        mat.%s *= clamp(lacc.%s, 0.0, 1.0);\n        }\n", part[k], part[k]);
    }
    w(s, "        v_col%d = mat;\n    }\n", j);
}

std::string vertex_shader(const uint32_t* xf, uint8_t vflags) {
    std::string s = VS_HEAD;
    uint32_t nchan = xf[0x1009] & 3, ntg = xf[0x103F] & 15;
    if (ntg > 8) ntg = 8;
    for (uint32_t j = 0; j < nchan && j < 2; ++j) vs_channel(s, xf, (int)j);
    if (nchan == 0) s += "    v_col0 = a_col0;\n";
    if (nchan < 2) s += (vflags & VTX_COL1) ? "    v_col1 = a_col1;\n" : "    v_col1 = v_col0;\n";
    static const char* tcsrc[8] = {"a_tc01.xy", "a_tc01.zw", "a_tc23.xy", "a_tc23.zw",
                                   "a_tc45.xy", "a_tc45.zw", "a_tc67.xy", "a_tc67.zw"};
    static const char* tmidx[8] = {"a_mtx0.y", "a_mtx0.z", "a_mtx0.w", "a_mtx1.x",
                                   "a_mtx1.y", "a_mtx1.z", "a_mtx1.w", "a_mtx2.x"};
    bool dual = xf[0x1012] & 1;
    for (uint32_t i = 0; i < 8; ++i) {
        if (i >= ntg) { w(s, "    v_tc[%u] = vec3(0.0);\n", i); continue; }
        uint32_t tg = xf[0x1040 + i], proj = tg >> 1 & 1, ab11 = !(tg >> 2 & 1), type = tg >> 4 & 7,
                 src = tg >> 7 & 31, esrc = tg >> 12 & 7;
        w(s, "    {\n        vec4 s = ");
        switch (src) {
        case 0: s += "vec4(a_pos, 1.0);\n"; break;
        case 1: s += "vec4(a_nrm, 1.0);\n"; break;
        case 3: s += "vec4(a_tan, 1.0);\n"; break;
        case 4: s += "vec4(a_bin, 1.0);\n"; break;
        default:
            if (src >= 5 && src <= 12) w(s, "vec4(%s, 1.0, 1.0);\n", tcsrc[src - 5]);
            else s += "vec4(0.0, 0.0, 1.0, 1.0);\n";
        }
        if (ab11) s += "        s.z = 1.0;\n";
        s += "        vec3 t;\n";
        if (type == 0) {
            w(s, "        uint m = %s * 4u;\n", tmidx[i]);
            if (proj) s += "        t = vec3(dot(R(m), s), dot(R(m + 4u), s), dot(R(m + 8u), s));\n";
            else s += "        t = vec3(dot(R(m), s), dot(R(m + 4u), s), 1.0);\n";
            if (dual) {
                uint32_t pt = xf[0x1050 + i];
                if (pt >> 8 & 1) s += "        t = normalize(t);\n";
                w(s, "        uint pm = 0x500u + (XU(0x%Xu) & 63u) * 4u;\n", 0x1050 + i);
                s += "        vec4 t4 = vec4(t, 1.0);\n"
                     "        t = vec3(dot(R(pm), t4), dot(R(pm + 4u), t4), dot(R(pm + 8u), t4));\n";
            }
            // a zero q on the console: coordinates halved and clamped (Dolphin)
            if (proj) s += "        if (t.z == 0.0) t.xy = clamp(t.xy / 2.0, vec2(-1.0), vec2(1.0));\n";
        } else if (type == 1) {
            w(s, "        t = v_tc[%u];\n", esrc < i ? esrc : 0);   // emboss: the offset is not modelled
        } else {
            w(s, "        t = vec3(v_col%d.rg, 1.0);\n", type == 2 ? 0 : 1);
        }
        w(s, "        v_tc[%u] = t;\n    }\n", i);
    }
    s += "}\n";
    return s;
}

// ---- fragment shader --------------------------------------------------------------------------
const char* FS_HEAD = R"(#version 450 core
layout(std140, binding = 1) uniform PS {
    ivec4 u_reg[4];       // PREV, C0, C1, C2 as set by the game
    ivec4 u_konst[4];
    ivec4 u_alpha;        // alpha test references, destination alpha value
    vec4 u_texdim[8];     // xy: 1 / (map size * 128); zw: texcoord scale * 128
    ivec4 u_indscale[4];  // indirect stage: coordinate shift s, t
    ivec4 u_indmtx[6];    // indirect matrices, two rows each: (a, b, c, shift)
    ivec4 u_fogi;         // fog: B's magnitude, B's shift, colour (0xRRGGBB), EFB scale
    vec4 u_fogf;          // fog: A, C, the range's centre and half width (EFB pixels)
    vec4 u_fogk[3];       // fog range: the ten k coefficients (and the tenth again)
};
layout(binding = 0) uniform sampler2D s0;
layout(binding = 1) uniform sampler2D s1;
layout(binding = 2) uniform sampler2D s2;
layout(binding = 3) uniform sampler2D s3;
layout(binding = 4) uniform sampler2D s4;
layout(binding = 5) uniform sampler2D s5;
layout(binding = 6) uniform sampler2D s6;
layout(binding = 7) uniform sampler2D s7;
in vec4 v_col0;
in vec4 v_col1;
in vec3 v_tc[8];
layout(location = 0, index = 0) out vec4 o_col;
layout(location = 0, index = 1) out vec4 o_blend;
// The combiners' numbers are whole, but kept in floats, which hold them exactly
// (nothing passes 2^24): phone chips are quicker at it, and the Adreno 722's
// compiler gets some of the same sums wrong in integers.
vec4 S(sampler2D s, int map, vec2 c) {
    // c is in texels * 128; half a unit in, a sample that sits exactly on a
    // texel's edge (common under indirect offsets) picks the texel the
    // hardware's floor would, whatever the float rounding
    return round(texture(s, (c + 0.5) * u_texdim[map].xy) * 255.0);
}
vec3 low8(vec3 v) { return v - 256.0 * floor(v * 0.00390625); }        // the low 8 bits, of negative ones too
float low8(float v) { return v - 256.0 * floor(v * 0.00390625); }
int idot(ivec3 a, ivec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
void main() {
    vec4 prev = vec4(u_reg[0]), c0 = vec4(u_reg[1]), c1 = vec4(u_reg[2]), c2 = vec4(u_reg[3]);
    vec4 col0 = round(v_col0 * 255.0), col1 = round(v_col1 * 255.0);
    int alphabump = 0;
    vec4 tex, ras, konst;
)";

const char* CIN[16] = {"prev.rgb", "prev.aaa", "c0.rgb", "c0.aaa", "c1.rgb", "c1.aaa", "c2.rgb", "c2.aaa",
                       "tex.rgb", "tex.aaa", "ras.rgb", "ras.aaa", "vec3(255.0)", "vec3(128.0)", "konst.rgb",
                       "vec3(0.0)"};
const char* AIN[8] = {"prev.a", "c0.a", "c1.a", "c2.a", "tex.a", "ras.a", "konst.a", "0.0"};
const char* REG[4] = {"prev", "c0", "c1", "c2"};

std::string swizzle(const uint32_t* bp, uint32_t table) {
    const char* ch = "rgba";
    uint32_t a = bp[0xF6 + 2 * table], b = bp[0xF7 + 2 * table];
    return std::string(".") + ch[a & 3] + ch[a >> 2 & 3] + ch[b & 3] + ch[b >> 2 & 3];
}

std::string kcolor(uint32_t sel) {
    static const int frac[8] = {255, 223, 191, 159, 128, 96, 64, 32};
    char b[64];
    if (sel < 8) std::snprintf(b, sizeof b, "vec3(%d.0)", frac[sel]);
    else if (sel >= 12 && sel < 16) std::snprintf(b, sizeof b, "vec3(u_konst[%u].rgb)", sel - 12);
    else if (sel >= 16) std::snprintf(b, sizeof b, "vec3(u_konst[%u].%c%c%c)", sel & 3, "rgba"[(sel - 16) / 4],
                                      "rgba"[(sel - 16) / 4], "rgba"[(sel - 16) / 4]);
    else std::snprintf(b, sizeof b, "vec3(0.0)");
    return b;
}
std::string kalpha(uint32_t sel) {
    static const int frac[8] = {255, 223, 191, 159, 128, 96, 64, 32};
    char b[64];
    if (sel < 8) std::snprintf(b, sizeof b, "%d.0", frac[sel]);
    else if (sel >= 16) std::snprintf(b, sizeof b, "float(u_konst[%u].%c)", sel & 3, "rgba"[(sel - 16) / 4]);
    else std::snprintf(b, sizeof b, "0.0");
    return b;
}

// one combiner, color (n = 3) or alpha (n = 1), into `out`; za, zb: the first
// and second input are zero
void combiner(std::string& s, uint32_t env, bool alpha, const char* out, bool za, bool zb) {
    uint32_t bias = env >> 16 & 3, op = env >> 18 & 1, clampv = env >> 19 & 1, scale = env >> 20 & 3;
    const char* T = alpha ? "float" : "vec3";
    const char* c = alpha ? ".a" : ".rgb";
    if (bias != 3) {
        // (td + bias) << sh, plus or minus (ta << 8) + (tb - ta) * (tc + (tc >> 7)) << sh, rounded, >> 8; then >> 1
        static const char* bv[3] = {"", " + 128.0", " - 128.0"};
        const char* mul = scale == 1 ? " * 2.0" : scale == 2 ? " * 4.0" : "";
        w(s, "        %s %s = (td%s%s)%s", T, out, c, bv[bias], mul);
        if (!(za && zb)) {
            w(s, " %s floor((", op ? "-" : "+");
            if (za) w(s, "tb%s * (tc%s + step(128.0, tc%s))", c, c, c);
            else if (zb) w(s, "ta%s * (256.0 - tc%s - step(128.0, tc%s))", c, c, c);
            else w(s, "ta%s * 256.0 + (tb%s - ta%s) * (tc%s + step(128.0, tc%s))", c, c, c, c, c);
            w(s, ")%s * 0.00390625 + %s)", mul, op ? "0.49609375" : "0.5");
        }
        s += ";\n";
        if (scale == 3) w(s, "        %s = floor(%s * 0.5);\n", out, out);
    } else {
        uint32_t mode = scale << 1 | op;
        const char* cmp = (mode & 1) ? "==" : ">";
        if (mode < 6) {
            static const char* pack[3] = {"%s.r", "(%s.r + %s.g * 256.0)", "(%s.r + %s.g * 256.0 + %s.b * 65536.0)"};
            char A[64], B[64];
            std::snprintf(A, sizeof A, pack[mode / 2], "ta", "ta", "ta");
            std::snprintf(B, sizeof B, pack[mode / 2], "tb", "tb", "tb");
            w(s, "        %s %s = td%s + ((%s %s %s) ? tc%s : %s(0.0));\n", T, out, c, A, cmp, B, c, T);
        } else if (alpha) {
            w(s, "        float %s = td.a + ((ta.a %s tb.a) ? tc.a : 0.0);\n", out, cmp);
        } else {
            w(s, "        vec3 %s = td.rgb + vec3(%s(ta.rgb, tb.rgb)) * tc.rgb;\n", out,
              (mode & 1) ? "equal" : "greaterThan");
        }
    }
    if (clampv) w(s, "        %s = clamp(%s, 0.0, 255.0);\n", out, out);
    else w(s, "        %s = clamp(%s, -1024.0, 1023.0);\n", out, out);
}
const char* acmp(uint32_t c) {
    static const char* t[8] = {"false", "a < %s", "a == %s", "a <= %s", "a > %s", "a != %s", "a >= %s", "true"};
    return t[c & 7];
}

// Fog, after the alpha test, on the colour only (after Dolphin's software
// renderer). The depth is the EFB's 24-bit Z; ze is A / (B_mag - (Z >> B_shift))
// in perspective, A * Z in orthographic, times the range adjustment (the
// distance from the screen's centre) if enabled; fog = clamp(ze - C, 0, 1),
// through the exponential curves; the colour moves toward the fog colour by
// fog in 1/256ths.
void fog(std::string& s, const uint32_t* bp) {
    uint32_t fsel = bp[0xF1] >> 21 & 7, ortho = bp[0xF1] >> 20 & 1, range = bp[0xE8] >> 10 & 1;
    if (!fsel) return;
    s += "    {\n"
         "        uint zc = uint(clamp(gl_FragCoord.z, 0.0, 1.0) * 16777215.0);\n";
    if (ortho) s += "        float ze = u_fogf.x * float(zc) / 16777215.0;\n";
    else s += "        float ze = u_fogf.x * 16777215.0 / float(u_fogi.x - int(zc >> uint(u_fogi.y)));\n";
    if (range)
        s += "        float off = (gl_FragCoord.x / float(u_fogi.w) - u_fogf.z) / u_fogf.w;\n"
             "        float fi = clamp(9.0 - abs(off) * 9.0, 0.0, 9.0);\n"
             "        int lo = int(fi), hi = lo + 1;\n"
             "        float k = mix(u_fogk[hi >> 2][hi & 3], u_fogk[lo >> 2][lo & 3], float(hi) - fi);\n"
             "        ze *= sqrt(off * off + k * k) / k;\n";
    s += "        float f = clamp(ze - u_fogf.y, 0.0, 1.0);\n";
    switch (fsel) {
    case 4: s += "        f = 1.0 - exp2(-8.0 * f);\n"; break;
    case 5: s += "        f = 1.0 - exp2(-8.0 * f * f);\n"; break;
    case 6: s += "        f = exp2(-8.0 * (1.0 - f));\n"; break;
    case 7: s += "        f = exp2(-8.0 * (1.0 - f) * (1.0 - f));\n"; break;
    default: break;                                   // 2: linear (1 and 3 as linear)
    }
    s += "        float fo = floor(f * 256.0);\n"
         "        vec3 fc = vec3(ivec3(u_fogi.z >> 16, u_fogi.z >> 8, u_fogi.z) & 255);\n"
         "        fin.rgb = floor((fin.rgb * (256.0 - fo) + fc * fo) * 0.00390625);\n"
         "    }\n";
}

std::string fragment_shader(const uint32_t* bp) {
    std::string s = FS_HEAD;
    uint32_t gen = bp[0x00], ntev = (gen >> 10 & 15) + 1, nind = gen >> 16 & 7, ntg = gen & 15;
    if (nind > 4) nind = 4;
    const char* V2 = nind ? "ivec2" : "vec2";
    for (uint32_t i = 0; i < ntg && i < 8; ++i)
        // to fixed point by rounding: the rasterizer's own interpolation
        // lands on exact values where the float one falls just short
        w(s, "    %s uv%u = %s(round((v_tc[%u].z == 0.0 ? v_tc[%u].xy : v_tc[%u].xy / v_tc[%u].z) * u_texdim[%u].zw));\n",
          V2, i, V2, i, i, i, i, i);
    if (ntg == 0) w(s, "    %s uv0 = %s(0);\n", V2, V2);
    // whether a register is known to be within 0..255 (clamped): else its low 8 bits are taken where it is read
    bool in8[4][2] = {};
    auto low = [](const char* e, bool ok) { return ok ? std::string(e) : "low8(" + std::string(e) + ")"; };
    s += nind ? "    ivec2 tevcoord = ivec2(0), wrapped;\n" : "    vec2 tevcoord = vec2(0.0);\n";
    for (uint32_t i = 0; i < nind; ++i) {
        uint32_t ref = bp[0x27] >> (6 * i), map = ref & 7, tc = ref >> 3 & 7;
        if (tc >= ntg) tc = 0;
        w(s, "    ivec3 ind%u = ivec3(S(s%u, %u, vec2(uv%u >> u_indscale[%u].xy)).abg);\n", i, map, map, tc, i);
    }
    for (uint32_t st = 0; st < ntev; ++st) {
        uint32_t tref = bp[0x28 + st / 2] >> (12 * (st & 1)), map = tref & 7, tc = tref >> 3 & 7,
                 en = tref >> 6 & 1, chan = tref >> 7 & 7;
        bool has_tc = tc < ntg;
        if (!has_tc) tc = 0;
        uint32_t cmd = bp[0x10 + st], bt = cmd & 3, ifmt = cmd >> 2 & 3, ibias = cmd >> 4 & 7,
                 bs = cmd >> 7 & 3, mid = cmd >> 9 & 15, sw = cmd >> 13 & 7, tw = cmd >> 16 & 7,
                 addprev = cmd >> 20 & 1;
        w(s, "    // stage %u\n    {\n", st);
        if (bt < nind) {
            static const char* amask[4] = {"248", "224", "240", "248"};
            if (bs) w(s, "        alphabump = ind%u.%c & %s;\n", bt, "xyz"[bs - 1], amask[ifmt]);
            if (mid & 3) {
                static const char* fmask[4] = {"255", "31", "15", "7"};
                static const char* badd[4] = {"-128", "1", "1", "1"};
                w(s, "        ivec3 ic = ind%u & %s;\n", bt, fmask[ifmt]);
                for (int k = 0; k < 3; ++k)
                    if (ibias >> k & 1) w(s, "        ic.%c += %s;\n", "xyz"[k], badd[ifmt]);
                uint32_t mi = 2 * ((mid & 3) - 1), id = mid >> 2;
                if (id == 1) w(s, "        ivec2 tr = (uv%u * ic.xx) >> 8;\n", tc);
                else if (id == 2) w(s, "        ivec2 tr = (uv%u * ic.yy) >> 8;\n", tc);
                else w(s, "        ivec2 tr = ivec2(idot(u_indmtx[%u].xyz, ic), idot(u_indmtx[%u].xyz, ic)) >> 3;\n",
                       mi, mi + 1);
                w(s, "        int sh = u_indmtx[%u].w;\n        tr = sh >= 0 ? tr >> sh : tr << -sh;\n", mi);
            } else {
                s += "        ivec2 tr = ivec2(0);\n";
            }
            static const int wrap[8] = {0, 256, 128, 64, 32, 16, -1, -1};
            uint32_t wv[2] = {sw, tw};
            for (int k = 0; k < 2; ++k) {
                char c = "xy"[k];
                if (wv[k] == 0) w(s, "        wrapped.%c = uv%u.%c;\n", c, tc, c);
                else if (wrap[wv[k]] < 0) w(s, "        wrapped.%c = 0;\n", c);
                else w(s, "        wrapped.%c = uv%u.%c & %d;\n", c, tc, c, (wrap[wv[k]] << 7) - 1);
            }
            w(s, "        tevcoord %s wrapped + tr;\n", addprev ? "+=" : "=");
            s += "        tevcoord = (tevcoord << 8) >> 8;\n";
        } else if (en) {
            if (has_tc) w(s, "        tevcoord = uv%u;\n", tc);
            else w(s, "        tevcoord = %s(0);\n", V2);
        }
        uint32_t cenv = bp[0xC0 + 2 * st], aenv = bp[0xC1 + 2 * st];
        uint32_t rswap = aenv & 3, tswap = aenv >> 2 & 3;
        if (en) w(s, "        tex = S(s%u, %u, %s)%s;\n", map, map, nind ? "vec2(tevcoord)" : "tevcoord", swizzle(bp, tswap).c_str());
        else s += "        tex = vec4(0.0);\n";
        switch (chan) {
        case 0: w(s, "        ras = col0%s;\n", swizzle(bp, rswap).c_str()); break;
        case 1: w(s, "        ras = col1%s;\n", swizzle(bp, rswap).c_str()); break;
        case 5: s += "        ras = vec4(float(alphabump));\n"; break;
        case 6: s += "        ras = vec4(float(alphabump | (alphabump >> 5)));\n"; break;
        default: s += "        ras = vec4(0.0);\n"; break;
        }
        uint32_t ks = bp[0xF6 + st / 2] >> (10 * (st & 1)), kc = ks >> 4 & 31, ka = ks >> 9 & 31;
        w(s, "        konst = vec4(%s, %s);\n", kcolor(kc).c_str(), kalpha(ka).c_str());
        const bool kc8 = kc < 12, ka8 = ka < 16;         // fixed fractions; a register may hold more than 8 bits
        auto C = [&](uint32_t v) { return low(CIN[v], v < 8 ? in8[v / 2][v & 1] : v == 14 ? kc8 : true); };
        auto A = [&](uint32_t v) { return low(AIN[v], v < 4 ? in8[v][1] : v == 6 ? ka8 : true); };
        const uint32_t ca = cenv >> 12 & 15, cb = cenv >> 8 & 15, cc = cenv >> 4 & 15,
                       aa = aenv >> 13 & 7, ab = aenv >> 10 & 7, ac = aenv >> 7 & 7;
        w(s, "        vec4 ta = vec4(%s, %s);\n", C(ca).c_str(), A(aa).c_str());
        w(s, "        vec4 tb = vec4(%s, %s);\n", C(cb).c_str(), A(ab).c_str());
        w(s, "        vec4 tc = vec4(%s, %s);\n", C(cc).c_str(), A(ac).c_str());
        w(s, "        vec4 td = vec4(%s, %s);\n", CIN[cenv & 15], AIN[aenv >> 4 & 7]);
        combiner(s, cenv, false, "rc", ca == 15, cb == 15);
        combiner(s, aenv, true, "ra", aa == 7, ab == 7);
        w(s, "        %s.rgb = rc;\n        %s.a = ra;\n    }\n", REG[cenv >> 22 & 3], REG[aenv >> 22 & 3]);
        in8[cenv >> 22 & 3][0] = cenv >> 19 & 1;
        in8[aenv >> 22 & 3][1] = aenv >> 19 & 1;
    }
    w(s, "    vec4 fin = vec4(%s, %s);\n", low("prev.rgb", in8[0][0]).c_str(), low("prev.a", in8[0][1]).c_str());
    uint32_t at = bp[0xF3], c0 = at >> 16 & 7, c1 = at >> 19 & 7, logic = at >> 22 & 3;
    if (!(c0 == 7 && c1 == 7 && logic != 2)) {
        char t0[64], t1[64];
        s += "    float a = fin.a;\n";
        std::snprintf(t0, sizeof t0, acmp(c0), "float(u_alpha.x)");
        std::snprintf(t1, sizeof t1, acmp(c1), "float(u_alpha.y)");
        static const char* lg[4] = {"&&", "||", "!=", "=="};
        w(s, "    if (!((%s) %s (%s))) discard;\n", t0, lg[logic], t1);
    }
    fog(s, bp);
    s += "    o_blend = fin / 255.0;\n    o_col = o_blend;\n";
    if (bp[0x42] >> 8 & 1) s += "    o_col.a = float(u_alpha.z) / 255.0;\n";
    s += "}\n";
    return s;
}

}  // namespace

// ---- the general effect ------------------------------------------------------------------------
// One vertex and one fragment program that do what any generated one does, reading the registers as they draw
// instead of having them built in. Slow, but always there: it draws while the exact program is still being made, so
// that nothing waits for that. Every sum is one of whole numbers held in floats and comes out as the exact program's
// does; keep the two alike. The registers come packed (gx_shader_pack) as push constants.
//   g[3s], g[3s+1], g[3s+2]   stage s: colour env | konst colour << 24; alpha env | konst alpha << 24; indirect | texture reference << 21
//   g[48] the four swap tables   g[49] BP 0x00   g[50] BP 0xF3's upper half | destination alpha | second colour << 1 | fog << 4 | fog range << 8   g[51] BP 0x27
void gx_shader_pack(const uint32_t* bp, uint8_t vflags, uint32_t* g) {
    for (uint32_t s = 0; s < 16; ++s) {
        const uint32_t ks = bp[0xF6 + s / 2] >> (10 * (s & 1)), tref = bp[0x28 + s / 2] >> (12 * (s & 1));
        g[3 * s] = (bp[0xC0 + 2 * s] & 0xFFFFFF) | (ks >> 4 & 31) << 24;
        g[3 * s + 1] = (bp[0xC1 + 2 * s] & 0xFFFFFF) | (ks >> 9 & 31) << 24;
        g[3 * s + 2] = (bp[0x10 + s] & 0x1FFFFF) | (tref & 0x3FF) << 21;
    }
    g[48] = 0;
    for (uint32_t t = 0; t < 4; ++t) g[48] |= ((bp[0xF6 + 2 * t] & 15) | (bp[0xF7 + 2 * t] & 15) << 4) << (8 * t);
    g[49] = bp[0x00];
    g[50] = (bp[0xF3] & 0xFFFF0000) | (bp[0x42] >> 8 & 1) | (vflags & VTX_COL1 ? 2u : 0u) | (bp[0xF1] >> 20 & 15) << 4 | (bp[0xE8] >> 10 & 1) << 8;
    g[51] = bp[0x27];
}
static_assert(GX_SHADER_PACKED == 52);
namespace {
const char* GENERAL_PUSH = "layout(push_constant) uniform Packed { uint g[52]; };\n";
const char* GENERAL_VS = R"(
    v_col0 = vec4(0.0);
    v_col1 = vec4(0.0);
    for (int i = 0; i < 8; ++i) v_tc[i] = vec3(0.0);
    uint nchan = XU(0x1009u) & 3u, ntg = min(XU(0x103Fu) & 15u, 8u);
    for (uint j = 0u; j < min(nchan, 2u); ++j) {
        vec4 vc = j == 0u ? a_col0 : a_col1, mreg = C(0x100Cu + j), areg = C(0x100Au + j);
        uint cc = XU(0x100Eu + j), ac = XU(0x1010u + j);
        vec4 mat = vec4((cc & 1u) != 0u ? vc.rgb : mreg.rgb, (ac & 1u) != 0u ? vc.a : mreg.a);
        for (int k = 0; k < 2; ++k) {
            uint c = k == 0 ? cc : ac;
            if ((c >> 1 & 1u) == 0u) continue;
            uint mask = (c >> 2 & 15u) | (c >> 11 & 15u) << 4;
            vec4 lacc = (c >> 6 & 1u) != 0u ? vc : areg;
            for (uint i = 0u; i < 8u; ++i)
                if ((mask >> i & 1u) != 0u) lacc += light(i, c >> 9 & 3u, c >> 7 & 3u, pos, nrm);
            if (k == 0) mat.rgb *= clamp(lacc.rgb, 0.0, 1.0);
            else mat.a *= clamp(lacc.a, 0.0, 1.0);
        }
        if (j == 0u) v_col0 = mat;
        else v_col1 = mat;
    }
    if (nchan == 0u) v_col0 = a_col0;
    if (nchan < 2u) v_col1 = (g[50] & 2u) != 0u ? a_col1 : v_col0;
    vec2 tcsrc[8] = vec2[8](a_tc01.xy, a_tc01.zw, a_tc23.xy, a_tc23.zw, a_tc45.xy, a_tc45.zw, a_tc67.xy, a_tc67.zw);
    uint tmidx[8] = uint[8](a_mtx0.y, a_mtx0.z, a_mtx0.w, a_mtx1.x, a_mtx1.y, a_mtx1.z, a_mtx1.w, a_mtx2.x);
    bool dual = (XU(0x1012u) & 1u) != 0u;
    for (uint i = 0u; i < ntg; ++i) {
        uint tg = XU(0x1040u + i), type = tg >> 4 & 7u, src = tg >> 7 & 31u, esrc = tg >> 12 & 7u;
        bool proj = (tg >> 1 & 1u) != 0u;
        vec4 s = vec4(0.0, 0.0, 1.0, 1.0);
        if (src == 0u) s = vec4(a_pos, 1.0);
        else if (src == 1u) s = vec4(a_nrm, 1.0);
        else if (src == 3u) s = vec4(a_tan, 1.0);
        else if (src == 4u) s = vec4(a_bin, 1.0);
        else if (src >= 5u && src <= 12u) s = vec4(tcsrc[src - 5u], 1.0, 1.0);
        if ((tg >> 2 & 1u) == 0u) s.z = 1.0;
        vec3 t;
        if (type == 0u) {
            uint m = tmidx[i] * 4u;
            t = vec3(dot(R(m), s), dot(R(m + 4u), s), 1.0);
            if (proj) t.z = dot(R(m + 8u), s);
            if (dual) {
                uint pt = XU(0x1050u + i);
                if ((pt >> 8 & 1u) != 0u) t = normalize(t);
                uint pm = 0x500u + (pt & 63u) * 4u;
                vec4 t4 = vec4(t, 1.0);
                t = vec3(dot(R(pm), t4), dot(R(pm + 4u), t4), dot(R(pm + 8u), t4));
            }
            if (proj && t.z == 0.0) t.xy = clamp(t.xy / 2.0, vec2(-1.0), vec2(1.0));
        } else if (type == 1u) t = v_tc[esrc < i ? esrc : 0u];
        else t = vec3(type == 2u ? v_col0.rg : v_col1.rg, 1.0);
        v_tc[i] = t;
    }
}
)";
const char* GENERAL_FS_TOP = R"(vec4 r[4];              // PREV, C0, C1, C2
vec4 tex, ras, konst;
vec4 fetch(uint map, vec2 c) {
    int m = int(map);
    switch (m) {
    case 0: return S(s0, m, c);
    case 1: return S(s1, m, c);
    case 2: return S(s2, m, c);
    case 3: return S(s3, m, c);
    case 4: return S(s4, m, c);
    case 5: return S(s5, m, c);
    case 6: return S(s6, m, c);
    default: return S(s7, m, c);
    }
}
vec4 swapped(vec4 v, uint table) {
    uint t = g[48] >> (8u * table);
    return vec4(v[t & 3u], v[t >> 2 & 3u], v[t >> 4 & 3u], v[t >> 6 & 3u]);
}
vec3 cin(uint v) {
    if (v >= 14u) return v == 14u ? konst.rgb : vec3(0.0);
    if (v >= 12u) return vec3(v == 12u ? 255.0 : 128.0);
    vec4 q = v < 8u ? r[v >> 1] : v < 10u ? tex : ras;
    return (v & 1u) != 0u ? q.aaa : q.rgb;
}
float ain(uint v) { return v < 4u ? r[v].a : v == 4u ? tex.a : v == 5u ? ras.a : v == 6u ? konst.a : 0.0; }
float share(uint sel) { return sel == 0u ? 255.0 : sel == 1u ? 223.0 : sel == 2u ? 191.0 : sel == 3u ? 159.0 : sel == 4u ? 128.0 : sel == 5u ? 96.0 : sel == 6u ? 64.0 : 32.0; }
// one combiner, for the colour (all three) or the alpha (the first counts); ta and tb whole, for the comparisons
vec3 combine(uint env, vec4 ta, vec4 tb, vec3 a, vec3 b, vec3 c, vec3 d) {
    uint bias = env >> 16 & 3u, op = env >> 18 & 1u, scale = env >> 20 & 3u;
    vec3 v;
    if (bias != 3u) {
        float mul = scale == 1u ? 2.0 : scale == 2u ? 4.0 : 1.0;
        vec3 l = (a * 256.0 + (b - a) * (c + step(128.0, c))) * mul * 0.00390625;
        v = (d + (bias == 1u ? 128.0 : bias == 2u ? -128.0 : 0.0)) * mul;
        if (op != 0u) v -= floor(l + 0.49609375);
        else v += floor(l + 0.5);
        if (scale == 3u) v = floor(v * 0.5);
    } else if (scale < 3u) {
        float A = ta.r, B = tb.r;
        if (scale >= 1u) { A += ta.g * 256.0; B += tb.g * 256.0; }
        if (scale == 2u) { A += ta.b * 65536.0; B += tb.b * 65536.0; }
        v = d + ((op != 0u ? A == B : A > B) ? c : vec3(0.0));
    } else v = d + vec3(op != 0u ? equal(a, b) : greaterThan(a, b)) * c;
    return (env >> 19 & 1u) != 0u ? clamp(v, 0.0, 255.0) : clamp(v, -1024.0, 1023.0);
}
bool passes(uint c, float a, float ref) {
    return c == 0u ? false : c == 1u ? a < ref : c == 2u ? a == ref : c == 3u ? a <= ref : c == 4u ? a > ref : c == 5u ? a != ref : c == 6u ? a >= ref : true;
}
)";
const char* GENERAL_FS = R"(void main() {
    vec4 col0 = round(v_col0 * 255.0), col1 = round(v_col1 * 255.0);
    vec3 tci[8] = vec3[8](v_tc[0], v_tc[1], v_tc[2], v_tc[3], v_tc[4], v_tc[5], v_tc[6], v_tc[7]);
    for (int i = 0; i < 4; ++i) r[i] = vec4(u_reg[i]);
    uint ntev = (g[49] >> 10 & 15u) + 1u, nind = min(g[49] >> 16 & 7u, 4u), ntg = g[49] & 15u;
    ivec2 uv[8];
    for (uint i = 0u; i < 8u; ++i)
        uv[i] = i < ntg ? ivec2(round((tci[i].z == 0.0 ? tci[i].xy : tci[i].xy / tci[i].z) * u_texdim[i].zw)) : ivec2(0);
    ivec3 ind[4] = ivec3[4](ivec3(0), ivec3(0), ivec3(0), ivec3(0));
    for (uint i = 0u; i < nind; ++i) {
        uint ref = g[51] >> (6u * i), at = ref >> 3 & 7u;
        if (at >= ntg) at = 0u;
        ind[i] = ivec3(fetch(ref & 7u, vec2(uv[at] >> u_indscale[i].xy)).abg);
    }
    ivec2 tevcoord = ivec2(0);
    int alphabump = 0;
    for (uint st = 0u; st < ntev; ++st) {
        uint cenv = g[3u * st], aenv = g[3u * st + 1u], cmd = g[3u * st + 2u], tref = cmd >> 21;
        uint map = tref & 7u, tcn = tref >> 3 & 7u, chan = tref >> 7 & 7u, bt = cmd & 3u;
        bool en = (tref >> 6 & 1u) != 0u, has = tcn < ntg;
        if (!has) tcn = 0u;
        if (bt < nind) {
            uint fmt = cmd >> 2 & 3u, ibias = cmd >> 4 & 7u, bs = cmd >> 7 & 3u, mid = cmd >> 9 & 15u;
            if (bs != 0u) alphabump = ind[bt][bs - 1u] & (fmt == 1u ? 224 : fmt == 2u ? 240 : 248);
            ivec2 tr = ivec2(0);
            if ((mid & 3u) != 0u) {
                ivec3 ic = ind[bt] & (fmt == 0u ? 255 : fmt == 1u ? 31 : fmt == 2u ? 15 : 7);
                ic += ivec3(ibias & 1u, ibias >> 1 & 1u, ibias >> 2 & 1u) * (fmt == 0u ? -128 : 1);
                uint mi = 2u * ((mid & 3u) - 1u), id = mid >> 2;
                if (id == 1u) tr = (uv[tcn] * ic.xx) >> 8;
                else if (id == 2u) tr = (uv[tcn] * ic.yy) >> 8;
                else tr = ivec2(idot(u_indmtx[mi].xyz, ic), idot(u_indmtx[mi + 1u].xyz, ic)) >> 3;
                int sh = u_indmtx[mi].w;
                tr = sh >= 0 ? tr >> sh : tr << -sh;
            }
            ivec2 wrapped;
            for (int k = 0; k < 2; ++k) {
                uint w = cmd >> (13 + 3 * k) & 7u;
                wrapped[k] = w == 0u ? uv[tcn][k] : w >= 6u ? 0 : uv[tcn][k] & ((256 >> int(w - 1u) << 7) - 1);
            }
            tevcoord = (cmd >> 20 & 1u) != 0u ? tevcoord + wrapped + tr : wrapped + tr;
            tevcoord = (tevcoord << 8) >> 8;
        } else if (en) tevcoord = has ? uv[tcn] : ivec2(0);
        tex = en ? swapped(fetch(map, vec2(tevcoord)), aenv >> 2 & 3u) : vec4(0.0);
        ras = chan == 0u ? swapped(col0, aenv & 3u) : chan == 1u ? swapped(col1, aenv & 3u) : chan == 5u ? vec4(float(alphabump)) :
              chan == 6u ? vec4(float(alphabump | (alphabump >> 5))) : vec4(0.0);
        uint kc = cenv >> 24, ka = aenv >> 24;
        konst.rgb = kc < 8u ? vec3(share(kc)) : kc < 12u ? vec3(0.0) : kc < 16u ? vec3(u_konst[kc - 12u].rgb) : vec3(float(u_konst[kc & 3u][(kc - 16u) / 4u]));
        konst.a = ka < 8u ? share(ka) : ka < 16u ? 0.0 : float(u_konst[ka & 3u][(ka - 16u) / 4u]);
        vec4 ta = vec4(low8(cin(cenv >> 12 & 15u)), low8(ain(aenv >> 13 & 7u))), tb = vec4(low8(cin(cenv >> 8 & 15u)), low8(ain(aenv >> 10 & 7u)));
        vec4 tc = vec4(low8(cin(cenv >> 4 & 15u)), low8(ain(aenv >> 7 & 7u))), td = vec4(cin(cenv & 15u), ain(aenv >> 4 & 7u));
        vec3 rc = combine(cenv, ta, tb, ta.rgb, tb.rgb, tc.rgb, td.rgb);
        float ra = combine(aenv, ta, tb, ta.aaa, tb.aaa, tc.aaa, td.aaa).x;
        r[cenv >> 22 & 3u].rgb = rc;
        r[aenv >> 22 & 3u].a = ra;
    }
    vec4 fin = vec4(low8(r[0].rgb), low8(r[0].a));
    uint c0 = g[50] >> 16 & 7u, c1 = g[50] >> 19 & 7u, logic = g[50] >> 22 & 3u;
    bool p0 = passes(c0, fin.a, float(u_alpha.x)), p1 = passes(c1, fin.a, float(u_alpha.y));
    if (!(logic == 0u ? p0 && p1 : logic == 1u ? p0 || p1 : logic == 2u ? p0 != p1 : p0 == p1)) discard;
    uint fsel = g[50] >> 5 & 7u;
    if (fsel != 0u) {
        uint zc = uint(clamp(gl_FragCoord.z, 0.0, 1.0) * 16777215.0);
        float ze = (g[50] >> 4 & 1u) != 0u ? u_fogf.x * float(zc) / 16777215.0 : u_fogf.x * 16777215.0 / float(u_fogi.x - int(zc >> uint(u_fogi.y)));
        if ((g[50] >> 8 & 1u) != 0u) {
            float off = (gl_FragCoord.x / float(u_fogi.w) - u_fogf.z) / u_fogf.w;
            float fi = clamp(9.0 - abs(off) * 9.0, 0.0, 9.0);
            int lo = int(fi), hi = lo + 1;
            float k = mix(u_fogk[hi >> 2][hi & 3], u_fogk[lo >> 2][lo & 3], float(hi) - fi);
            ze *= sqrt(off * off + k * k) / k;
        }
        float f = clamp(ze - u_fogf.y, 0.0, 1.0);
        if (fsel == 4u) f = 1.0 - exp2(-8.0 * f);
        else if (fsel == 5u) f = 1.0 - exp2(-8.0 * f * f);
        else if (fsel == 6u) f = exp2(-8.0 * (1.0 - f));
        else if (fsel == 7u) f = exp2(-8.0 * (1.0 - f) * (1.0 - f));
        float fo = floor(f * 256.0);
        vec3 fc = vec3(ivec3(u_fogi.z >> 16, u_fogi.z >> 8, u_fogi.z) & 255);
        fin.rgb = floor((fin.rgb * (256.0 - fo) + fc * fo) * 0.00390625);
    }
    o_blend = fin / 255.0;
    o_col = o_blend;
    if ((g[50] & 1u) != 0u) o_col.a = float(u_alpha.z) / 255.0;
}
)";
}  // namespace
void gx_shader_general(std::string& vs, std::string& fs) {
    vs = VS_HEAD;
    vs.insert(vs.find("out vec4 v_col0;"), GENERAL_PUSH);
    vs += GENERAL_VS;
    fs = FS_HEAD;
    fs.resize(fs.find("void main()"));
    fs.insert(fs.find("in vec4 v_col0;"), GENERAL_PUSH);
    fs += std::string(GENERAL_FS_TOP) + GENERAL_FS;
}
// The registers that change the generated code, each masked to the bits the
// generator reads: the program's key, and a line of the renderer's shader
// list, from which the same code is generated again on registers that are
// zero but for these (video.cpp checks that it is).
int gx_shader_regs(const uint32_t* bp, const uint32_t* xf, uint8_t vflags, GxShaderReg* out) {
    int n = 0;
    auto B = [&](uint32_t a, uint32_t v) { out[n++] = {'b', (uint16_t)a, v}; };
    auto X = [&](uint32_t a, uint32_t v) { out[n++] = {'x', (uint16_t)a, v}; };
    uint32_t nchan = xf[0x1009] & 3, ntg = xf[0x103F] & 15;
    X(0x1009, nchan);
    X(0x103F, ntg);
    X(0x1012, xf[0x1012] & 1);
    out[n++] = {'v', 0, (uint32_t)(vflags & VTX_COL1)};
    for (uint32_t j = 0; j < nchan && j < 2; ++j) { X(0x100E + j, xf[0x100E + j]); X(0x1010 + j, xf[0x1010 + j]); }
    for (uint32_t i = 0; i < ntg && i < 8; ++i) { X(0x1040 + i, xf[0x1040 + i]); X(0x1050 + i, xf[0x1050 + i] & 0x100); }
    uint32_t gen = bp[0x00], ntev = (gen >> 10 & 15) + 1;
    B(0x00, gen & 0x73C0F);                          // texgens, TEV and indirect stages
    for (uint32_t s = 0; s < ntev; ++s) {
        B(0xC0 + 2 * s, bp[0xC0 + 2 * s]);
        B(0xC1 + 2 * s, bp[0xC1 + 2 * s]);
        B(0x10 + s, bp[0x10 + s]);
    }
    for (uint32_t i = 0; i < (ntev + 1) / 2; ++i) B(0x28 + i, bp[0x28 + i]);
    for (uint32_t i = 0; i < 8; ++i) B(0xF6 + i, bp[0xF6 + i]);
    B(0xF3, bp[0xF3] & 0xFFFF0000);
    B(0x27, bp[0x27]);
    B(0x42, bp[0x42] & 0x100);
    if (bp[0xF1] >> 21 & 7) { B(0xF1, bp[0xF1] & 0xF00000); B(0xE8, bp[0xE8] & 0x400); }   // fog
    else B(0xF1, 0);
    return n;
}

std::string gx_shader_key(const uint32_t* bp, const uint32_t* xf, uint8_t vflags) {
    GxShaderReg r[GX_SHADER_REGS_MAX];
    int n = gx_shader_regs(bp, xf, vflags, r);
    std::string k;
    k.reserve(8 * (size_t)n);
    for (int i = 0; i < n; ++i) {
        uint32_t a = (uint32_t)r[i].space << 16 | r[i].addr;
        k.append(reinterpret_cast<const char*>(&a), 4);
        k.append(reinterpret_cast<const char*>(&r[i].value), 4);
    }
    return k;
}

void gx_shader_gen(const uint32_t* bp, const uint32_t* xf, uint8_t vflags, std::string& vs, std::string& fs) {
    vs = vertex_shader(xf, vflags);
    fs = fragment_shader(bp);
    // WIIKIT_SHADERSALT=word: a comment in every program, new code to the
    // driver and to the shader cache (debugging: a first run's links, where
    // the driver's own cache has seen them all)
    static const char* salt = std::getenv("WIIKIT_SHADERSALT");
    if (salt) {
        std::string c = std::string("// ") + salt + "\n";
        vs += c;
        fs += c;
    }
}
