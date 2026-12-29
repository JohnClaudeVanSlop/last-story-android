// wiikit runtime — the OpenGL 4.5 core functions the renderer uses, loaded
// through SDL (video.cpp defines them and gl_load fills them in; on OpenGL ES,
// gles.cpp does, with stand-ins for what ES has not).
#pragma once
#include <GL/glcorearb.h>
#include <cstdint>
#include <string>

#define WIIKIT_GL_FUNCS(X)                                                                          \
    X(PFNGLGETERRORPROC, glGetError)                                                                \
    X(PFNGLGETSTRINGPROC, glGetString)                                                              \
    X(PFNGLENABLEPROC, glEnable)                                                                    \
    X(PFNGLDISABLEPROC, glDisable)                                                                  \
    X(PFNGLISENABLEDPROC, glIsEnabled)                                                              \
    X(PFNGLGETINTEGERVPROC, glGetIntegerv)                                                          \
    X(PFNGLVIEWPORTPROC, glViewport)                                                                \
    X(PFNGLVIEWPORTINDEXEDFPROC, glViewportIndexedf)                                                \
    X(PFNGLSCISSORPROC, glScissor)                                                                  \
    X(PFNGLCLEARPROC, glClear)                                                                      \
    X(PFNGLCLEARCOLORPROC, glClearColor)                                                            \
    X(PFNGLCLEARDEPTHPROC, glClearDepth)                                                            \
    X(PFNGLCOLORMASKPROC, glColorMask)                                                              \
    X(PFNGLDEPTHMASKPROC, glDepthMask)                                                              \
    X(PFNGLDEPTHFUNCPROC, glDepthFunc)                                                              \
    X(PFNGLBLENDFUNCSEPARATEPROC, glBlendFuncSeparate)                                              \
    X(PFNGLBLENDEQUATIONPROC, glBlendEquation)                                                      \
    X(PFNGLLOGICOPPROC, glLogicOp)                                                                  \
    X(PFNGLCULLFACEPROC, glCullFace)                                                                \
    X(PFNGLFRONTFACEPROC, glFrontFace)                                                              \
    X(PFNGLPIXELSTOREIPROC, glPixelStorei)                                                          \
    X(PFNGLDRAWARRAYSPROC, glDrawArrays)                                                            \
    X(PFNGLDRAWELEMENTSBASEVERTEXPROC, glDrawElementsBaseVertex)                                    \
    X(PFNGLMULTIDRAWARRAYSPROC, glMultiDrawArrays)                                                  \
    X(PFNGLMULTIDRAWELEMENTSBASEVERTEXPROC, glMultiDrawElementsBaseVertex)                          \
    X(PFNGLCLIPCONTROLPROC, glClipControl)                                                          \
    X(PFNGLDEBUGMESSAGECALLBACKPROC, glDebugMessageCallback)                                        \
    X(PFNGLCREATESHADERPROC, glCreateShader)                                                        \
    X(PFNGLSHADERSOURCEPROC, glShaderSource)                                                        \
    X(PFNGLCOMPILESHADERPROC, glCompileShader)                                                      \
    X(PFNGLGETSHADERIVPROC, glGetShaderiv)                                                          \
    X(PFNGLGETSHADERINFOLOGPROC, glGetShaderInfoLog)                                                \
    X(PFNGLDELETESHADERPROC, glDeleteShader)                                                        \
    X(PFNGLCREATEPROGRAMPROC, glCreateProgram)                                                      \
    X(PFNGLATTACHSHADERPROC, glAttachShader)                                                        \
    X(PFNGLLINKPROGRAMPROC, glLinkProgram)                                                          \
    X(PFNGLGETPROGRAMIVPROC, glGetProgramiv)                                                        \
    X(PFNGLGETPROGRAMINFOLOGPROC, glGetProgramInfoLog)                                              \
    X(PFNGLPROGRAMPARAMETERIPROC, glProgramParameteri)                                              \
    X(PFNGLDELETEPROGRAMPROC, glDeleteProgram)                                                      \
    X(PFNGLGETPROGRAMBINARYPROC, glGetProgramBinary)                                                \
    X(PFNGLPROGRAMBINARYPROC, glProgramBinary)                                                      \
    X(PFNGLUSEPROGRAMPROC, glUseProgram)                                                            \
    X(PFNGLGETUNIFORMLOCATIONPROC, glGetUniformLocation)                                            \
    X(PFNGLPROGRAMUNIFORM1IPROC, glProgramUniform1i)                                                \
    X(PFNGLPROGRAMUNIFORM4IPROC, glProgramUniform4i)                                                \
    X(PFNGLCREATEBUFFERSPROC, glCreateBuffers)                                                      \
    X(PFNGLNAMEDBUFFERSTORAGEPROC, glNamedBufferStorage)                                            \
    X(PFNGLNAMEDBUFFERSUBDATAPROC, glNamedBufferSubData)                                            \
    X(PFNGLBINDBUFFERBASEPROC, glBindBufferBase)                                                    \
    X(PFNGLBINDBUFFERRANGEPROC, glBindBufferRange)                                                  \
    X(PFNGLMAPNAMEDBUFFERRANGEPROC, glMapNamedBufferRange)                                          \
    X(PFNGLFENCESYNCPROC, glFenceSync)                                                              \
    X(PFNGLCLIENTWAITSYNCPROC, glClientWaitSync)                                                    \
    X(PFNGLDELETESYNCPROC, glDeleteSync)                                                            \
    X(PFNGLCREATEVERTEXARRAYSPROC, glCreateVertexArrays)                                            \
    X(PFNGLBINDVERTEXARRAYPROC, glBindVertexArray)                                                  \
    X(PFNGLVERTEXARRAYVERTEXBUFFERPROC, glVertexArrayVertexBuffer)                                  \
    X(PFNGLVERTEXARRAYELEMENTBUFFERPROC, glVertexArrayElementBuffer)                                \
    X(PFNGLENABLEVERTEXARRAYATTRIBPROC, glEnableVertexArrayAttrib)                                  \
    X(PFNGLVERTEXARRAYATTRIBFORMATPROC, glVertexArrayAttribFormat)                                  \
    X(PFNGLVERTEXARRAYATTRIBIFORMATPROC, glVertexArrayAttribIFormat)                                \
    X(PFNGLVERTEXARRAYATTRIBBINDINGPROC, glVertexArrayAttribBinding)                                \
    X(PFNGLVERTEXATTRIB4FPROC, glVertexAttrib4f)                                                    \
    X(PFNGLCREATETEXTURESPROC, glCreateTextures)                                                    \
    X(PFNGLTEXTURESTORAGE2DPROC, glTextureStorage2D)                                                \
    X(PFNGLTEXTURESUBIMAGE2DPROC, glTextureSubImage2D)                                              \
    X(PFNGLTEXTUREPARAMETERIPROC, glTextureParameteri)                                              \
    X(PFNGLBINDTEXTUREUNITPROC, glBindTextureUnit)                                                  \
    X(PFNGLDELETETEXTURESPROC, glDeleteTextures)                                                    \
    X(PFNGLGETTEXTUREIMAGEPROC, glGetTextureImage)                                                  \
    X(PFNGLFINISHPROC, glFinish) \
    X(PFNGLDELETEBUFFERSPROC, glDeleteBuffers) \
    X(PFNGLREADPIXELSPROC, glReadPixels)                                                            \
    X(PFNGLCREATESAMPLERSPROC, glCreateSamplers)                                                    \
    X(PFNGLSAMPLERPARAMETERIPROC, glSamplerParameteri)                                              \
    X(PFNGLSAMPLERPARAMETERFPROC, glSamplerParameterf)                                              \
    X(PFNGLBINDSAMPLERPROC, glBindSampler)                                                          \
    X(PFNGLCREATEFRAMEBUFFERSPROC, glCreateFramebuffers)                                            \
    X(PFNGLDELETEFRAMEBUFFERSPROC, glDeleteFramebuffers)                                            \
    X(PFNGLNAMEDFRAMEBUFFERTEXTUREPROC, glNamedFramebufferTexture)                                  \
    X(PFNGLBINDFRAMEBUFFERPROC, glBindFramebuffer)                                                  \
    X(PFNGLBLITNAMEDFRAMEBUFFERPROC, glBlitNamedFramebuffer)                                        \
    X(PFNGLCHECKNAMEDFRAMEBUFFERSTATUSPROC, glCheckNamedFramebufferStatus)                          \
    X(PFNGLBINDBUFFERPROC, glBindBuffer)                                                            \
    X(PFNGLCREATEQUERIESPROC, glCreateQueries)                                                      \
    X(PFNGLQUERYCOUNTERPROC, glQueryCounter)                                                        \
    X(PFNGLGETQUERYOBJECTUI64VPROC, glGetQueryObjectui64v)

#define WIIKIT_GL_DECLARE(T, n) extern T n;
WIIKIT_GL_FUNCS(WIIKIT_GL_DECLARE)
#undef WIIKIT_GL_DECLARE

// ---- OpenGL ES 3.2 (gles.cpp) -------------------------------------------------------------------
extern bool g_es;                    // the renderer runs on ES: always on Android, elsewhere with WIIKIT_GLES=1
extern bool g_es31;                  // a test on ES 3.1 (video_run)
bool gles_left_out(const char* what);               // WIIKIT_GLES_WITHOUT names it
struct GlesHas { bool clip_control = false, dual_source = false, buffer_storage = false, multi_draw = false, timer = false; };
extern GlesHas g_gles;
bool gles_load();
std::string gles_shader(const std::string& glsl450, bool fragment);
std::string gles_tag();              // for the shader cache: what gles_shader's code depends on

// XF memory as the ES shaders read it: only the parts that exist, one after
// another. A draw then costs 3.3 KB of uniforms and not 16.7.
struct GlesXfPart { uint32_t from, to, at; };
constexpr GlesXfPart GLES_XF[] = {{0, 0x100, 0}, {0x400, 0x460, 0x100}, {0x500, 0x600, 0x160}, {0x600, 0x680, 0x260}, {0x1000, 0x1058, 0x2E0}};
constexpr uint32_t GLES_XF_WORDS = 0x338;
constexpr uint32_t gles_xf(uint32_t a) {
    for (const GlesXfPart& p : GLES_XF) if (a >= p.from && a < p.to) return a - p.from + p.at;
    return a;
}
