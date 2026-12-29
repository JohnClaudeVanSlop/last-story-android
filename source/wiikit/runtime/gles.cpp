// wiikit runtime — the renderer on OpenGL ES 3.2: gl.h's functions filled in
// from an ES driver, and a stand-in for each that ES has not.
//
// video.cpp is written for OpenGL 4.5 with direct state access. ES names no
// object without binding it, so the stand-ins bind: buffers at the copy
// target, textures at a unit no draw samples, framebuffers with the binding
// put back after. They also keep the state they set and leave out calls that
// change nothing: on a phone every call into the driver costs more.
//
// What ES has only as an extension is asked for at the start (g_gles), and
// video.cpp goes another way without it. WIIKIT_GLES_WITHOUT=a,b,... leaves
// some out on purpose, to test those ways where the driver has them all:
//   clip_control, blend_func_extended, buffer_storage, multi_draw, timer, and for the
//   shader list (video.cpp) worker, parallel
#include "gl.h"
#include "rt.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <string>
#include <vector>

bool g_es = false, g_es31 = false;
GlesHas g_gles;

namespace {

// ES's own, that glcorearb.h's desktop table in gl.h has no place for
#define ES_FUNCS(X)                                              \
    X(PFNGLACTIVETEXTUREPROC, glActiveTexture)                   \
    X(PFNGLBINDTEXTUREPROC, glBindTexture)                       \
    X(PFNGLGENTEXTURESPROC, glGenTextures)                       \
    X(PFNGLTEXSTORAGE2DPROC, glTexStorage2D)                     \
    X(PFNGLTEXSUBIMAGE2DPROC, glTexSubImage2D)                   \
    X(PFNGLTEXPARAMETERIPROC, glTexParameteri)                   \
    X(PFNGLGENBUFFERSPROC, glGenBuffers)                         \
    X(PFNGLBUFFERDATAPROC, glBufferData)                         \
    X(PFNGLBUFFERSUBDATAPROC, glBufferSubData)                   \
    X(PFNGLMAPBUFFERRANGEPROC, glMapBufferRange)                 \
    X(PFNGLGENSAMPLERSPROC, glGenSamplers)                       \
    X(PFNGLGENFRAMEBUFFERSPROC, glGenFramebuffers)               \
    X(PFNGLFRAMEBUFFERTEXTURE2DPROC, glFramebufferTexture2D)     \
    X(PFNGLBLITFRAMEBUFFERPROC, glBlitFramebuffer)               \
    X(PFNGLCHECKFRAMEBUFFERSTATUSPROC, glCheckFramebufferStatus) \
    X(PFNGLGENVERTEXARRAYSPROC, glGenVertexArrays)               \
    X(PFNGLBINDVERTEXBUFFERPROC, glBindVertexBuffer)             \
    X(PFNGLENABLEVERTEXATTRIBARRAYPROC, glEnableVertexAttribArray) \
    X(PFNGLVERTEXATTRIBFORMATPROC, glVertexAttribFormat)         \
    X(PFNGLVERTEXATTRIBIFORMATPROC, glVertexAttribIFormat)       \
    X(PFNGLVERTEXATTRIBBINDINGPROC, glVertexAttribBinding)       \
    X(PFNGLCLEARDEPTHFPROC, glClearDepthf)                       \
    X(PFNGLGETSTRINGIPROC, glGetStringi)

// the driver's functions that a stand-in of the same name keeps the state for
#define ES_KEPT(X)                                               \
    X(PFNGLENABLEPROC, glEnable)                                 \
    X(PFNGLDISABLEPROC, glDisable)                               \
    X(PFNGLISENABLEDPROC, glIsEnabled)                           \
    X(PFNGLVIEWPORTPROC, glViewport)                             \
    X(PFNGLSCISSORPROC, glScissor)                               \
    X(PFNGLCOLORMASKPROC, glColorMask)                           \
    X(PFNGLDEPTHMASKPROC, glDepthMask)                           \
    X(PFNGLDEPTHFUNCPROC, glDepthFunc)                           \
    X(PFNGLBLENDFUNCSEPARATEPROC, glBlendFuncSeparate)           \
    X(PFNGLBLENDEQUATIONPROC, glBlendEquation)                   \
    X(PFNGLCULLFACEPROC, glCullFace)                             \
    X(PFNGLUSEPROGRAMPROC, glUseProgram)                         \
    X(PFNGLBINDVERTEXARRAYPROC, glBindVertexArray)               \
    X(PFNGLBINDSAMPLERPROC, glBindSampler)                       \
    X(PFNGLDELETETEXTURESPROC, glDeleteTextures)                 \
    X(PFNGLBINDFRAMEBUFFERPROC, glBindFramebuffer)               \
    X(PFNGLDELETEFRAMEBUFFERSPROC, glDeleteFramebuffers)

struct Es {
#define ES_MEMBER(T, n) T n = nullptr;
    ES_FUNCS(ES_MEMBER)
    ES_KEPT(ES_MEMBER)
#undef ES_MEMBER
    PFNGLBUFFERSTORAGEPROC glBufferStorage = nullptr;
    PFNGLMULTIDRAWARRAYSPROC glMultiDrawArrays = nullptr;
    PFNGLMULTIDRAWELEMENTSBASEVERTEXPROC glMultiDrawElementsBaseVertex = nullptr;
    PFNGLGENQUERIESPROC glGenQueries = nullptr;
    PFNGLDRAWELEMENTSBASEVERTEXPROC glDrawElementsBaseVertex = nullptr;
} es;

// ---- state kept --------------------------------------------------------------------------------
constexpr int UNITS = 16, EDIT = UNITS - 1;         // EDIT: the unit textures are made and filled at
struct State {
    int unit = -1;
    GLuint tex[UNITS] = {}, sampler[UNITS] = {};
    GLuint draw = ~0u, read = ~0u, prog = ~0u, vao = ~0u;
    int caps[5] = {-1, -1, -1, -1, -1};
    int view[4] = {-1, -1, -1, -1}, cut[4] = {-1, -1, -1, -1};
    int color = -1, depth = -1;
    GLenum func = 0, eq = 0, cull = 0, blend[4] = {~0u, ~0u, ~0u, ~0u};
} st;

int cap_index(GLenum cap) {
    switch (cap) {
    case GL_SCISSOR_TEST: return 0;
    case GL_DEPTH_TEST: return 1;
    case GL_BLEND: return 2;
    case GL_CULL_FACE: return 3;
    case GL_DITHER: return 4;
    default: return -1;
    }
}
void set_cap(GLenum cap, bool on) {
    if (cap == GL_COLOR_LOGIC_OP) return;                       // not in ES: video.cpp blends in its place
    int i = cap_index(cap);
    if (i >= 0) { if (st.caps[i] == (int)on) return; st.caps[i] = on; }
    on ? es.glEnable(cap) : es.glDisable(cap);
}
void APIENTRY s_enable(GLenum cap) { set_cap(cap, true); }
void APIENTRY s_disable(GLenum cap) { set_cap(cap, false); }
GLboolean APIENTRY s_is_enabled(GLenum cap) {
    int i = cap_index(cap);
    return i >= 0 && st.caps[i] >= 0 ? (GLboolean)st.caps[i] : es.glIsEnabled(cap);
}
bool same4(int (&was)[4], int a, int b, int c, int d) {
    if (was[0] == a && was[1] == b && was[2] == c && was[3] == d) return true;
    was[0] = a; was[1] = b; was[2] = c; was[3] = d;
    return false;
}
void APIENTRY s_viewport(GLint x, GLint y, GLsizei w, GLsizei h) { if (!same4(st.view, x, y, w, h)) es.glViewport(x, y, w, h); }
void APIENTRY s_scissor(GLint x, GLint y, GLsizei w, GLsizei h) { if (!same4(st.cut, x, y, w, h)) es.glScissor(x, y, w, h); }
void APIENTRY s_color_mask(GLboolean r, GLboolean g, GLboolean b, GLboolean a) {
    int m = (r != 0) | (g != 0) << 1 | (b != 0) << 2 | (a != 0) << 3;
    if (m != st.color) { st.color = m; es.glColorMask(r, g, b, a); }
}
void APIENTRY s_depth_mask(GLboolean on) { if (st.depth != (on != 0)) { st.depth = on != 0; es.glDepthMask(on); } }
void APIENTRY s_depth_func(GLenum f) { if (st.func != f) { st.func = f; es.glDepthFunc(f); } }
void APIENTRY s_blend_eq(GLenum e) { if (st.eq != e) { st.eq = e; es.glBlendEquation(e); } }
void APIENTRY s_blend_func(GLenum a, GLenum b, GLenum c, GLenum d) {
    if (st.blend[0] == a && st.blend[1] == b && st.blend[2] == c && st.blend[3] == d) return;
    st.blend[0] = a; st.blend[1] = b; st.blend[2] = c; st.blend[3] = d;
    es.glBlendFuncSeparate(a, b, c, d);
}
void APIENTRY s_cull(GLenum f) { if (st.cull != f) { st.cull = f; es.glCullFace(f); } }
void APIENTRY s_use(GLuint p) { if (st.prog != p) { st.prog = p; es.glUseProgram(p); } }
void APIENTRY s_bind_vao(GLuint v) { if (st.vao != v) { st.vao = v; es.glBindVertexArray(v); } }

// ---- textures ----------------------------------------------------------------------------------
void bind_at(int unit, GLuint name) {
    if (st.tex[unit] == name) return;
    if (st.unit != unit) { st.unit = unit; es.glActiveTexture(GL_TEXTURE0 + (GLenum)unit); }
    st.tex[unit] = name;
    es.glBindTexture(GL_TEXTURE_2D, name);
}
void edit(GLuint name) {                             // bound where nothing samples, and that unit the active one
    bind_at(EDIT, name);
    if (st.unit != EDIT) { st.unit = EDIT; es.glActiveTexture(GL_TEXTURE0 + EDIT); }
}
void APIENTRY s_create_textures(GLenum, GLsizei n, GLuint* t) {
    es.glGenTextures(n, t);
    for (GLsizei i = 0; i < n; ++i) edit(t[i]);
}
void APIENTRY s_texture_storage(GLuint t, GLsizei levels, GLenum f, GLsizei w, GLsizei h) {
    edit(t);
    es.glTexStorage2D(GL_TEXTURE_2D, levels, f, w, h);
}
void APIENTRY s_texture_sub(GLuint t, GLint l, GLint x, GLint y, GLsizei w, GLsizei h, GLenum f, GLenum ty, const void* p) {
    edit(t);
    es.glTexSubImage2D(GL_TEXTURE_2D, l, x, y, w, h, f, ty, p);
}
void APIENTRY s_texture_param(GLuint t, GLenum k, GLint v) { edit(t); es.glTexParameteri(GL_TEXTURE_2D, k, v); }
void APIENTRY s_bind_unit(GLuint unit, GLuint t) { bind_at((int)unit, t); }
void APIENTRY s_delete_textures(GLsizei n, const GLuint* t) {
    for (GLsizei i = 0; i < n; ++i)
        for (GLuint& b : st.tex) if (b == t[i]) b = 0;          // the driver unbinds it as well
    es.glDeleteTextures(n, t);
}
void APIENTRY s_create_samplers(GLsizei n, GLuint* s) { es.glGenSamplers(n, s); for (GLsizei i = 0; i < n; ++i) { es.glBindSampler(EDIT, s[i]); } es.glBindSampler(EDIT, 0); }
void APIENTRY s_bind_sampler(GLuint unit, GLuint s) {
    if (unit < (GLuint)UNITS) { if (st.sampler[unit] == s) return; st.sampler[unit] = s; }
    es.glBindSampler(unit, s);
}
void APIENTRY s_sampler_f(GLuint s, GLenum k, GLfloat v);
PFNGLSAMPLERPARAMETERFPROC es_sampler_f = nullptr;
void APIENTRY s_sampler_f(GLuint s, GLenum k, GLfloat v) {
    if (k == GL_TEXTURE_LOD_BIAS) return;                       // not in ES: the shader adds it (video.cpp)
    es_sampler_f(s, k, v);
}

// ---- framebuffers ------------------------------------------------------------------------------
void APIENTRY s_bind_fbo(GLenum target, GLuint f) {
    if (target == GL_READ_FRAMEBUFFER) { if (st.read == f) return; st.read = f; }
    else if (target == GL_DRAW_FRAMEBUFFER) { if (st.draw == f) return; st.draw = f; }
    else { if (st.read == f && st.draw == f) return; st.read = st.draw = f; }
    es.glBindFramebuffer(target, f);
}
struct Bound {                                       // what was bound is bound again after
    GLuint d = st.draw, r = st.read;
    ~Bound() { s_bind_fbo(GL_DRAW_FRAMEBUFFER, d == ~0u ? 0 : d); s_bind_fbo(GL_READ_FRAMEBUFFER, r == ~0u ? 0 : r); }
};
void APIENTRY s_create_fbos(GLsizei n, GLuint* f) {
    Bound keep;
    es.glGenFramebuffers(n, f);
    for (GLsizei i = 0; i < n; ++i) s_bind_fbo(GL_DRAW_FRAMEBUFFER, f[i]);
}
void APIENTRY s_delete_fbos(GLsizei n, const GLuint* f) {
    for (GLsizei i = 0; i < n; ++i) {
        if (st.draw == f[i]) st.draw = 0;
        if (st.read == f[i]) st.read = 0;
    }
    es.glDeleteFramebuffers(n, f);
}
void APIENTRY s_fbo_texture(GLuint f, GLenum at, GLuint t, GLint l) {
    Bound keep;
    s_bind_fbo(GL_DRAW_FRAMEBUFFER, f);
    es.glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, at, GL_TEXTURE_2D, t, l);
}
GLenum APIENTRY s_fbo_status(GLuint f, GLenum) {
    Bound keep;
    s_bind_fbo(GL_DRAW_FRAMEBUFFER, f);
    return es.glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
}
void APIENTRY s_blit(GLuint r, GLuint d, GLint a, GLint b, GLint c, GLint e, GLint f, GLint g, GLint h, GLint i, GLbitfield m, GLenum how) {
    Bound keep;
    s_bind_fbo(GL_READ_FRAMEBUFFER, r);
    s_bind_fbo(GL_DRAW_FRAMEBUFFER, d);
    es.glBlitFramebuffer(a, b, c, e, f, g, h, i, m, how);
}
void APIENTRY s_get_image(GLuint t, GLint l, GLenum f, GLenum ty, GLsizei size, void* px) {
    static GLuint fbo = 0;
    if (!fbo) s_create_fbos(1, &fbo);
    Bound keep;
    s_bind_fbo(GL_READ_FRAMEBUFFER, fbo);
    es.glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, l);
    edit(t);
    GLint w = 0, h = 0;                              // ES 3.1 tells a level's size
    static auto level = reinterpret_cast<PFNGLGETTEXLEVELPARAMETERIVPROC>(SDL_GL_GetProcAddress("glGetTexLevelParameteriv"));
    level(GL_TEXTURE_2D, l, GL_TEXTURE_WIDTH, &w);
    level(GL_TEXTURE_2D, l, GL_TEXTURE_HEIGHT, &h);
    if ((size_t)w * h * 4 <= (size_t)size) glReadPixels(0, 0, w, h, f, ty, px);
    es.glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
}
void APIENTRY s_clear_depth(GLdouble d) { es.glClearDepthf((GLfloat)d); }

// ---- buffers -----------------------------------------------------------------------------------
void edit_buffer(GLuint b) { glBindBuffer(GL_COPY_WRITE_BUFFER, b); }
void APIENTRY s_create_buffers(GLsizei n, GLuint* b) { es.glGenBuffers(n, b); for (GLsizei i = 0; i < n; ++i) edit_buffer(b[i]); }
void APIENTRY s_buffer_storage(GLuint b, GLsizeiptr size, const void* p, GLbitfield flags) {
    edit_buffer(b);
    if (es.glBufferStorage && flags & GL_MAP_PERSISTENT_BIT) es.glBufferStorage(GL_COPY_WRITE_BUFFER, size, p, flags);
    else es.glBufferData(GL_COPY_WRITE_BUFFER, size, p, p ? GL_STATIC_DRAW : GL_DYNAMIC_DRAW);
}
void APIENTRY s_buffer_sub(GLuint b, GLintptr at, GLsizeiptr n, const void* p) {
    edit_buffer(b);
    es.glBufferSubData(GL_COPY_WRITE_BUFFER, at, n, p);
}
void* APIENTRY s_map(GLuint b, GLintptr at, GLsizeiptr n, GLbitfield flags) {
    edit_buffer(b);
    return es.glMapBufferRange(GL_COPY_WRITE_BUFFER, at, n, flags);
}

// ---- vertex arrays -----------------------------------------------------------------------------
void APIENTRY s_create_vaos(GLsizei n, GLuint* v) { es.glGenVertexArrays(n, v); for (GLsizei i = 0; i < n; ++i) s_bind_vao(v[i]); }
void APIENTRY s_vao_vertices(GLuint v, GLuint at, GLuint b, GLintptr off, GLsizei stride) { s_bind_vao(v); es.glBindVertexBuffer(at, b, off, stride); }
// the index buffer belongs to the vertex array: which one each has now, and the one video.cpp gave it
struct Elements { GLuint now = 0, own = 0; };
std::unordered_map<GLuint, Elements> elements;
void use_elements(GLuint b) {                         // 0: video.cpp's own (the quads')
    Elements& e = elements[st.vao];
    if (!b) b = e.own;
    if (e.now != b) { e.now = b; glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, b); }
}
void APIENTRY s_vao_elements(GLuint v, GLuint b) { s_bind_vao(v); elements[v].own = b; use_elements(b); }
void APIENTRY s_vao_enable(GLuint v, GLuint a) { s_bind_vao(v); es.glEnableVertexAttribArray(a); }
void APIENTRY s_vao_format(GLuint v, GLuint a, GLint n, GLenum t, GLboolean norm, GLuint off) { s_bind_vao(v); es.glVertexAttribFormat(a, n, t, norm, off); }
void APIENTRY s_vao_iformat(GLuint v, GLuint a, GLint n, GLenum t, GLuint off) { s_bind_vao(v); es.glVertexAttribIFormat(a, n, t, off); }
void APIENTRY s_vao_binding(GLuint v, GLuint a, GLuint b) { s_bind_vao(v); es.glVertexAttribBinding(a, b); }

// ---- draws -------------------------------------------------------------------------------------
// A driver without several draws in one (Adreno): the pieces of a draw, a dozen
// strips on average, 15000 a frame in the first boss fight, each cost it a
// draw call. They lie one after another in the vertex buffer, so one draw with
// an index list does it, 0xFFFF where the next strip begins. The lists depend
// on the pieces' lengths alone, come back every frame, and are written once.
struct Joined { std::vector<GLsizei> n; uint32_t at, count; };
struct Joins {
    static constexpr uint32_t MAX = 4u << 20;         // indices, two bytes each
    std::unordered_multimap<uint64_t, Joined> known;
    GLuint buf = 0;
    uint16_t* map = nullptr;
    uint32_t used = MAX;
    void fresh() {
        known.clear();
        if (buf) {                                    // the driver keeps it for the draws under way
            for (auto& [v, e] : elements) if (e.now == buf) e.now = ~0u;
            glDeleteBuffers(1, &buf);
            rt_log("video: lists of joined strips started over");
        }
        s_create_buffers(1, &buf);
        const GLbitfield keep = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
        s_buffer_storage(buf, (GLsizeiptr)MAX * 2, nullptr, es.glBufferStorage ? keep : GL_DYNAMIC_STORAGE_BIT);
        map = es.glBufferStorage ? (uint16_t*)s_map(buf, 0, (GLsizeiptr)MAX * 2, keep) : nullptr;
        used = 0;
    }
    const Joined& get(const GLsizei* n, GLsizei k, uint32_t total) {
        uint64_t h = 1469598103934665603ull;
        for (GLsizei i = 0; i < k; ++i) h = (h ^ (uint64_t)n[i]) * 1099511628211ull;
        for (auto [a, b] = known.equal_range(h); a != b; ++a)
            if (a->second.n.size() == (size_t)k && std::equal(n, n + k, a->second.n.begin())) return a->second;
        const uint32_t count = total + (uint32_t)k - 1;
        if (used + count > MAX) fresh();
        static std::vector<uint16_t> ix;
        ix.clear();
        uint32_t v = 0;
        for (GLsizei i = 0; i < k; ++i) {
            if (i) ix.push_back(0xFFFF);
            for (GLsizei j = 0; j < n[i]; ++j) ix.push_back((uint16_t)v++);
        }
        if (map) std::memcpy(map + used, ix.data(), ix.size() * 2);
        else s_buffer_sub(buf, (GLintptr)used * 2, (GLsizeiptr)ix.size() * 2, ix.data());
        auto it = known.emplace(h, Joined{std::vector<GLsizei>(n, n + k), used, count});
        used = (used + count + 1) & ~1u;
        return it->second;
    }
} joins;
bool join = true;                                     // WIIKIT_GLES_WITHOUT=join: one draw call a piece

void APIENTRY s_elements(GLenum mode, GLsizei n, GLenum type, const void* at, GLint base) {
    use_elements(0);
    es.glDrawElementsBaseVertex(mode, n, type, at, base);
}
void APIENTRY s_multi_arrays(GLenum mode, const GLint* first, const GLsizei* n, GLsizei k) {
    if (es.glMultiDrawArrays) { es.glMultiDrawArrays(mode, first, n, k); return; }
    const int each = mode == GL_TRIANGLES ? 3 : mode == GL_LINES ? 2 : mode == GL_POINTS ? 1 : 0;   // else strips and fans
    for (GLsizei i = 0; i < k;) {
        GLsizei e = i + 1;
        uint32_t total = (uint32_t)n[i];
        if (join)                                     // as many as follow each other without a gap
            for (; e < k && first[e] == first[i] + (GLint)total && total + (uint32_t)n[e] < 65535 && (!each || total % (uint32_t)each == 0); ++e)
                total += (uint32_t)n[e];
        if (e == i + 1 || each) { if (total) glDrawArrays(mode, first[i], (GLsizei)total); }
        else {
            const Joined& j = joins.get(n + i, e - i, total);
            use_elements(joins.buf);
            es.glDrawElementsBaseVertex(mode, (GLsizei)j.count, GL_UNSIGNED_SHORT, (const void*)((uintptr_t)j.at * 2), first[i]);
        }
        i = e;
    }
}
void APIENTRY s_multi_elements(GLenum mode, const GLsizei* n, GLenum type, const void* const* at, GLsizei k, const GLint* base) {
    if (es.glMultiDrawElementsBaseVertex) { es.glMultiDrawElementsBaseVertex(mode, n, type, at, k, base); return; }
    for (GLsizei i = 0; i < k;) {                     // the quads: every piece starts the same list, which goes on as long
        GLsizei e = i + 1, total = n[i];
        if (join && mode == GL_TRIANGLES)
            for (; e < k && !at[e] && !at[i] && base[e] == base[i] + total / 6 * 4 && total + n[e] <= 65536 / 4 * 6; ++e) total += n[e];
        if (total) s_elements(mode, total, type, at[i], base[i]);
        i = e;
    }
}

// ---- nothing in ES -----------------------------------------------------------------------------
void APIENTRY s_logic_op(GLenum) {}
void APIENTRY s_viewport_f(GLuint, GLfloat, GLfloat, GLfloat, GLfloat) { rt_die("video: a viewport in fractions on OpenGL ES"); }
void APIENTRY s_clip_control(GLenum, GLenum) {}
void APIENTRY s_create_queries(GLenum, GLsizei n, GLuint* q) { es.glGenQueries(n, q); }
void APIENTRY s_no_counter(GLuint, GLenum) {}
void APIENTRY s_no_result(GLuint, GLenum, GLuint64*) {}

bool left_out(const char* what) {
    const char* e = std::getenv("WIIKIT_GLES_WITHOUT");
    if (!e) return false;
    return ("," + std::string(e) + ",").find("," + std::string(what) + ",") != std::string::npos;
}

}  // namespace

bool gles_left_out(const char* what) { return left_out(what); }

bool gles_load() {
    bool ok = true;
    auto get = [](const char* n) { return SDL_GL_GetProcAddress(n); };
    // everything ES shares with the desktop, under its own name; the rest below
#define ES_TRY(T, n) n = reinterpret_cast<T>(get(#n));
    WIIKIT_GL_FUNCS(ES_TRY)
#undef ES_TRY
#define ES_NEED(T, n)                                                                 \
    es.n = reinterpret_cast<T>(get(#n));                                              \
    if (!es.n) { rt_log("video: no %s", #n); ok = false; }
    ES_FUNCS(ES_NEED)
    ES_KEPT(ES_NEED)
#undef ES_NEED
    if (!ok || !glGetIntegerv || !glGetString) return false;
    // both are in ES 3.2; a 3.1 driver refuses them under these names, though it has them
    if (g_es31) glDrawElementsBaseVertex = reinterpret_cast<PFNGLDRAWELEMENTSBASEVERTEXPROC>(get("glDrawElementsBaseVertexEXT"));
    if (g_es31) glDebugMessageCallback = reinterpret_cast<PFNGLDEBUGMESSAGECALLBACKPROC>(get("glDebugMessageCallbackKHR"));

    std::string all = " ";
    GLint n = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &n);
    for (GLint i = 0; i < n; ++i) all += std::string((const char*)es.glGetStringi(GL_EXTENSIONS, (GLuint)i)) + " ";
    auto has = [&](const char* e) { return all.find(std::string(" ") + e + " ") != std::string::npos; };
    if (std::getenv("WIIKIT_GLES_LIST")) rt_log("video: extensions:%s", all.c_str());

    if (has("GL_EXT_clip_control") && !left_out("clip_control"))
        glClipControl = reinterpret_cast<PFNGLCLIPCONTROLPROC>(get("glClipControlEXT"));
    else glClipControl = nullptr;
    g_gles.clip_control = glClipControl != nullptr;
    if (!glClipControl) glClipControl = s_clip_control;

    g_gles.dual_source = has("GL_EXT_blend_func_extended") && !left_out("blend_func_extended");

    if (has("GL_EXT_buffer_storage") && !left_out("buffer_storage"))
        es.glBufferStorage = reinterpret_cast<PFNGLBUFFERSTORAGEPROC>(get("glBufferStorageEXT"));
    g_gles.buffer_storage = es.glBufferStorage != nullptr;

    if (!left_out("multi_draw")) {
        if (has("GL_EXT_multi_draw_arrays")) {
            es.glMultiDrawArrays = reinterpret_cast<PFNGLMULTIDRAWARRAYSPROC>(get("glMultiDrawArraysEXT"));
            es.glMultiDrawElementsBaseVertex = reinterpret_cast<PFNGLMULTIDRAWELEMENTSBASEVERTEXPROC>(get("glMultiDrawElementsBaseVertexEXT"));
        }
    }
    g_gles.multi_draw = es.glMultiDrawArrays && es.glMultiDrawElementsBaseVertex;

    if (has("GL_EXT_disjoint_timer_query") && !left_out("timer")) {
        es.glGenQueries = reinterpret_cast<PFNGLGENQUERIESPROC>(get("glGenQueriesEXT"));
        glQueryCounter = reinterpret_cast<PFNGLQUERYCOUNTERPROC>(get("glQueryCounterEXT"));
        glGetQueryObjectui64v = reinterpret_cast<PFNGLGETQUERYOBJECTUI64VPROC>(get("glGetQueryObjectui64vEXT"));
        g_gles.timer = es.glGenQueries && glQueryCounter && glGetQueryObjectui64v;
    }
    if (!g_gles.timer) { glQueryCounter = s_no_counter; glGetQueryObjectui64v = s_no_result; }

    es_sampler_f = glSamplerParameterf;
    glSamplerParameterf = s_sampler_f;
    glEnable = s_enable; glDisable = s_disable; glIsEnabled = s_is_enabled;
    glViewport = s_viewport; glScissor = s_scissor;
    glColorMask = s_color_mask; glDepthMask = s_depth_mask; glDepthFunc = s_depth_func;
    glBlendEquation = s_blend_eq; glBlendFuncSeparate = s_blend_func; glCullFace = s_cull;
    glUseProgram = s_use; glBindVertexArray = s_bind_vao; glBindSampler = s_bind_sampler;
    glDeleteTextures = s_delete_textures;
    glBindFramebuffer = s_bind_fbo; glDeleteFramebuffers = s_delete_fbos;
    glCreateTextures = s_create_textures; glTextureStorage2D = s_texture_storage;
    glTextureSubImage2D = s_texture_sub; glTextureParameteri = s_texture_param;
    glBindTextureUnit = s_bind_unit; glGetTextureImage = s_get_image; glCreateSamplers = s_create_samplers;
    glCreateFramebuffers = s_create_fbos; glNamedFramebufferTexture = s_fbo_texture;
    glCheckNamedFramebufferStatus = s_fbo_status; glBlitNamedFramebuffer = s_blit;
    glClearDepth = s_clear_depth;
    glCreateBuffers = s_create_buffers; glNamedBufferStorage = s_buffer_storage;
    glNamedBufferSubData = s_buffer_sub; glMapNamedBufferRange = s_map;
    glCreateVertexArrays = s_create_vaos; glVertexArrayVertexBuffer = s_vao_vertices;
    glVertexArrayElementBuffer = s_vao_elements; glEnableVertexArrayAttrib = s_vao_enable;
    glVertexArrayAttribFormat = s_vao_format; glVertexArrayAttribIFormat = s_vao_iformat;
    glVertexArrayAttribBinding = s_vao_binding;
    glMultiDrawArrays = s_multi_arrays; glMultiDrawElementsBaseVertex = s_multi_elements;
    es.glDrawElementsBaseVertex = glDrawElementsBaseVertex; glDrawElementsBaseVertex = s_elements;
    es.glEnable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
    join = !left_out("join");
    glLogicOp = s_logic_op; glViewportIndexedf = s_viewport_f;
    glCreateQueries = s_create_queries;

#define ES_CHECK(T, n) if (!n) { rt_log("video: no %s", #n); ok = false; }
    WIIKIT_GL_FUNCS(ES_CHECK)
#undef ES_CHECK
    rt_log("video: OpenGL ES: clip control %s, second blend colour %s, buffers kept mapped %s, several draws in one %s, GPU timer %s",
           g_gles.clip_control ? "yes" : "no", g_gles.dual_source ? "yes" : "no", g_gles.buffer_storage ? "yes" : "no",
           g_gles.multi_draw ? "yes" : "no", g_gles.timer ? "yes" : "no");
    return ok;
}

// raise the number when gles_shader writes other code
std::string gles_tag() {
    return std::string("es code 1") + (g_gles.clip_control ? " clip" : "") + (g_gles.dual_source ? " dual" : "") + '\0';
}

// A shader written for GLSL 4.50 (gxshader.cpp, video.cpp) as GLSL ES 3.20.
// XF memory is packed (gles_xf): each XF address in the code is a
// hexadecimal number with a u after it, and no other number is written so.
std::string gles_shader(const std::string& src, bool fragment) {
    const std::string first = "#version 450 core\n";
    if (src.compare(0, first.size(), first)) rt_die("video: a shader without the version line");
    std::string s = g_es31 ? "#version 310 es\n" : "#version 320 es\n";
    if (fragment && src.find("index = 1") != std::string::npos && g_gles.dual_source)
        s += "#extension GL_EXT_blend_func_extended : require\n";
    s += "precision highp float;\nprecision highp int;\nprecision highp sampler2D;\n";
    std::string body = src.substr(first.size());
    auto swap = [&](const std::string& a, const std::string& b) {
        size_t at = body.find(a);
        if (at == std::string::npos) return false;
        body.replace(at, a.size(), b);
        return true;
    };
    if (fragment) {
        if (!g_gles.dual_source) {
            swap("layout(location = 0, index = 0) out vec4 o_col;", "layout(location = 0) out vec4 o_col;");
            swap("layout(location = 0, index = 1) out vec4 o_blend;", "vec4 o_blend;");
        }
        swap("(c + 0.5) * u_texdim[map].xy)", "(c + 0.5) * u_texdim[map].xy, float(u_indscale[map >> 1][2 + (map & 1)]) / 32.0)");
        return s + body;
    }
    if (body.find("xf4[") != std::string::npos) {
        swap("xf4[0x416]", "xf4[" + std::to_string(GLES_XF_WORDS / 4) + "]; vec4 u_view");
        std::string out;
        for (size_t i = 0; i < body.size();) {
            if (body[i] == '0' && i + 1 < body.size() && body[i + 1] == 'x') {
                size_t e = i + 2;
                while (e < body.size() && std::isxdigit((unsigned char)body[e])) ++e;
                if (e < body.size() && body[e] == 'u') {
                    out += std::to_string(gles_xf((uint32_t)std::strtoul(body.c_str() + i, nullptr, 16))) + "u";
                    i = e + 1;
                    continue;
                }
            }
            out += body[i++];
        }
        body = std::move(out);
        // the viewport is in whole pixels here: the fraction, and what of the depth range the driver does not do
        swap("    gl_Position = clip;\n", std::string("    clip.xy = clip.xy * u_view.xy + clip.w * u_view.zw;\n") +
             (g_gles.clip_control ? "" : "    clip.z = 2.0 * clip.z - clip.w;\n") + "    gl_Position = clip;\n");
    }
    return s + body;
}
