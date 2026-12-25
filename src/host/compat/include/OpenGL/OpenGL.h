/* SnowBridge compat: the subset of Apple's CGL used by the VIM executor, on EGL.
 * See src/host/compat/cgl_egl.c.  Values mirror Apple's CGLTypes.h where the
 * executor compares against numbers it also gets from the guest. */
#ifndef SNOWBRIDGE_OPENGL_OPENGL_H
#define SNOWBRIDGE_OPENGL_OPENGL_H
#include <stdint.h>
#include <stddef.h>
#include <OpenGL/gl.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef int CGLError;
enum { kCGLNoError=0, kCGLBadAttribute=10000, kCGLBadProperty=10001, kCGLBadPixelFormat=10002,
    kCGLBadRendererInfo=10003, kCGLBadContext=10004, kCGLBadDrawable=10005, kCGLBadDisplay=10006,
    kCGLBadState=10007, kCGLBadValue=10008, kCGLBadMatch=10009, kCGLBadEnumeration=10010,
    kCGLBadOffScreen=10011, kCGLBadFullScreen=10012, kCGLBadWindow=10013, kCGLBadAddress=10014,
    kCGLBadCodeModule=10015, kCGLBadAlloc=10016, kCGLBadConnection=10017 };
typedef int32_t CGLPixelFormatAttribute;
enum { kCGLPFAAllRenderers=1, kCGLPFADoubleBuffer=5, kCGLPFAStereo=6, kCGLPFAAuxBuffers=7,
    kCGLPFAColorSize=8, kCGLPFAAlphaSize=11, kCGLPFADepthSize=12, kCGLPFAStencilSize=13,
    kCGLPFAAccumSize=14, kCGLPFAMinimumPolicy=51, kCGLPFAMaximumPolicy=52, kCGLPFAOffScreen=53,
    kCGLPFAFullScreen=54, kCGLPFASampleBuffers=55, kCGLPFASamples=56, kCGLPFAAuxDepthStencil=57,
    kCGLPFAColorFloat=58, kCGLPFAMultisample=59, kCGLPFASupersample=60, kCGLPFASampleAlpha=61,
    kCGLPFARendererID=70, kCGLPFASingleRenderer=71, kCGLPFANoRecovery=72, kCGLPFAAccelerated=73,
    kCGLPFAClosestPolicy=74, kCGLPFABackingStore=76, kCGLPFAWindow=80, kCGLPFACompliant=83,
    kCGLPFADisplayMask=84, kCGLPFAPBuffer=90, kCGLPFARemotePBuffer=91, kCGLPFAAllowOfflineRenderers=96,
    kCGLPFAAcceleratedCompute=97, kCGLPFAOpenGLProfile=99, kCGLPFASupportsAutomaticGraphicsSwitching=101,
    kCGLPFAVirtualScreenCount=128 };
enum { kCGLOGLPVersion_Legacy=0x1000, kCGLOGLPVersion_3_2_Core=0x3200, kCGLOGLPVersion_GL3_Core=0x3200,
    kCGLOGLPVersion_GL4_Core=0x4100 };
typedef int32_t CGLRendererProperty;
enum { kCGLRPOffScreen=53, kCGLRPFullScreen=54, kCGLRPRendererID=70, kCGLRPAccelerated=73, kCGLRPWindow=80,
    kCGLRPVideoMemory=120, kCGLRPTextureMemory=121, kCGLRPRendererCount=128, kCGLRPOnline=129,
    kCGLRPAcceleratedCompute=130, kCGLRPVideoMemoryMegabytes=131, kCGLRPTextureMemoryMegabytes=132 };
typedef int32_t CGLContextParameter;
enum { kCGLCPSwapInterval=222, kCGLCPCurrentRendererID=309, kCGLCPGPUVertexProcessing=310,
    kCGLCPGPUFragmentProcessing=311, kCGLCPHasDrawable=314, kCGLCPMPSwapsInFlight=315 };
typedef struct __GLIContextRec *GLIContext;
/* Apple's per-renderer dispatch table; only the entries the executor names are declared. The executor
 * never captures one (DGMipmapCaptureExecution is unused), these exist so its typed helpers compile. */
typedef struct GLIFunctionDispatch {
    void (*bind_texture)(GLIContext, GLenum, GLuint);
    void (*tex_parameteri)(GLIContext, GLenum, GLenum, GLint);
    void (*tex_image1D)(GLIContext, GLenum, GLint, GLint, GLsizei, GLint, GLenum, GLenum, const GLvoid *);
    void (*tex_image2D)(GLIContext, GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const GLvoid *);
    void (*tex_image3D)(GLIContext, GLenum, GLint, GLint, GLsizei, GLsizei, GLsizei, GLint, GLenum, GLenum, const GLvoid *);
    void (*tex_sub_image1D)(GLIContext, GLenum, GLint, GLint, GLsizei, GLenum, GLenum, const GLvoid *);
    void (*tex_sub_image2D)(GLIContext, GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const GLvoid *);
    void (*tex_sub_image3D)(GLIContext, GLenum, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei, GLenum, GLenum, const GLvoid *);
    void (*copy_tex_sub_image1D)(GLIContext, GLenum, GLint, GLint, GLint, GLint, GLsizei);
    void (*copy_tex_sub_image2D)(GLIContext, GLenum, GLint, GLint, GLint, GLint, GLint, GLsizei, GLsizei);
    void (*copy_tex_sub_image3D)(GLIContext, GLenum, GLint, GLint, GLint, GLint, GLint, GLint, GLsizei, GLsizei);
    void (*enable)(GLIContext, GLenum);
    void (*disable)(GLIContext, GLenum);
    void (*pixel_transferf)(GLIContext, GLenum, GLfloat);
    void (*pixel_transferi)(GLIContext, GLenum, GLint);
    void (*matrix_mode)(GLIContext, GLenum);
    void (*load_identity)(GLIContext);
    void (*load_matrixf)(GLIContext, const GLfloat *);
    void (*read_buffer)(GLIContext, GLenum);
} GLIFunctionDispatch;
typedef struct _CGLContextObject {
    GLIContext rend;            /* Apple field names; only the Metal-specific branches of the executor read them */
    GLIFunctionDispatch disp;
    void *impl;                 /* struct sb_cgl_context, private */
} *CGLContextObj;
typedef struct _CGLPixelFormatObject *CGLPixelFormatObj;
typedef struct _CGLRendererInfoObject *CGLRendererInfoObj;
typedef void *CGLShareGroupObj;   /* opaque; must stay `void *` (shared with the OpenCL executor's compat header) */
typedef void *CGLPBufferObj;

CGLError CGLChoosePixelFormat(const CGLPixelFormatAttribute *attribs, CGLPixelFormatObj *pix, GLint *npix);
CGLError CGLDestroyPixelFormat(CGLPixelFormatObj pix);
CGLError CGLDescribePixelFormat(CGLPixelFormatObj pix, GLint pix_num, CGLPixelFormatAttribute attrib, GLint *value);
CGLError CGLQueryRendererInfo(GLuint display_mask, CGLRendererInfoObj *rend, GLint *nrend);
CGLError CGLDestroyRendererInfo(CGLRendererInfoObj rend);
CGLError CGLDescribeRenderer(CGLRendererInfoObj rend, GLint rend_num, CGLRendererProperty prop, GLint *value);
CGLError CGLCreateContext(CGLPixelFormatObj pix, CGLContextObj share, CGLContextObj *ctx);
CGLError CGLDestroyContext(CGLContextObj ctx);
CGLContextObj CGLRetainContext(CGLContextObj ctx);
void CGLReleaseContext(CGLContextObj ctx);
CGLError CGLCopyContext(CGLContextObj src, CGLContextObj dst, GLbitfield mask);
CGLPixelFormatObj CGLGetPixelFormat(CGLContextObj ctx);
CGLShareGroupObj CGLGetShareGroup(CGLContextObj ctx);
CGLError CGLSetCurrentContext(CGLContextObj ctx);
CGLContextObj CGLGetCurrentContext(void);
CGLError CGLGetVirtualScreen(CGLContextObj ctx, GLint *screen);
CGLError CGLSetVirtualScreen(CGLContextObj ctx, GLint screen);
CGLError CGLGetParameter(CGLContextObj ctx, CGLContextParameter pname, GLint *params);
CGLError CGLSetParameter(CGLContextObj ctx, CGLContextParameter pname, const GLint *params);
CGLError CGLFlushDrawable(CGLContextObj ctx);
CGLError CGLSetFullScreen(CGLContextObj ctx);
CGLError CGLSetFullScreenOnDisplay(CGLContextObj ctx, GLuint display_mask);
CGLError CGLSetPBuffer(CGLContextObj ctx, CGLPBufferObj pbuffer, GLenum face, GLint level, GLint screen);
const char *CGLErrorString(CGLError error);

/* SnowBridge extensions (not Apple API). */
/* Native handles of a share group, for cl_khr_gl_sharing: EGLDisplay / EGLContext of the
 * group's canonical (first-created) context. Returns 0 on success. */
/* 1 while the current context is between glBegin and glEnd (see cgl_egl.c CGLSetCurrentContext) */
int SBCGLCurrentContextInBegin(void);
int SBCGLShareGroupGetEGL(CGLShareGroupObj group, void **egl_display, void **egl_context);
#ifdef __cplusplus
}
#endif
#endif
