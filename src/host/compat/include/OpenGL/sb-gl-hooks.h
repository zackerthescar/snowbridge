/* Executor-visible replacements for GL entry points (implemented in cgl_iosurface.c / apple_emul.c).
 * gen-glproc.py turns each SB_EMULATE line into `#define glName sb_xxx` for direct calls and into a table entry
 * so dlsym(RTLD_DEFAULT,"glName") lookups return the replacement too. */
#ifndef SB_GL_HOOKS_H
#define SB_GL_HOOKS_H
#ifdef __cplusplus
extern "C" {
#endif
/* ---- IOSurface-texture coherence hooks (cgl_iosurface.c) ---- */
void sb_hook_glBindTexture(GLenum target, GLuint texture); /* SB_EMULATE glBindTexture sb_hook_glBindTexture : GL_VERSION_1_1 */
void sb_hook_glDeleteTextures(GLsizei n, const GLuint *textures); /* SB_EMULATE glDeleteTextures sb_hook_glDeleteTextures : GL_VERSION_1_1 */
void sb_hook_glTexImage2D(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const void *pixels); /* SB_EMULATE glTexImage2D sb_hook_glTexImage2D : GL_VERSION_1_1 */
void sb_hook_glTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height, GLenum format, GLenum type, const void *pixels); /* SB_EMULATE glTexSubImage2D sb_hook_glTexSubImage2D : GL_VERSION_1_1 */
void sb_hook_glCopyTexImage2D(GLenum target, GLint level, GLenum internalformat, GLint x, GLint y, GLsizei width, GLsizei height, GLint border); /* SB_EMULATE glCopyTexImage2D sb_hook_glCopyTexImage2D : GL_VERSION_1_1 */
void sb_hook_glCopyTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint x, GLint y, GLsizei width, GLsizei height); /* SB_EMULATE glCopyTexSubImage2D sb_hook_glCopyTexSubImage2D : GL_VERSION_1_1 */
void sb_hook_glFramebufferTexture2D(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level); /* SB_EMULATE glFramebufferTexture2D sb_hook_glFramebufferTexture2D : GL_VERSION_3_0, GL_ARB_framebuffer_object */
void sb_hook_glFramebufferTexture2DEXT(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level); /* SB_EMULATE glFramebufferTexture2DEXT sb_hook_glFramebufferTexture2DEXT : GL_EXT_framebuffer_object, GL_VERSION_3_0 */
/* ---- Apple pixel-store state and transfer wrappers (pixelstore.c) ---- */
void sb_hook_glPixelStorei(GLenum pname, GLint param); /* SB_EMULATE glPixelStorei sb_hook_glPixelStorei : GL_VERSION_1_1 */
void sb_hook_glPixelStoref(GLenum pname, GLfloat param); /* SB_EMULATE glPixelStoref sb_hook_glPixelStoref : GL_VERSION_1_1 */
void sb_hook_glGetIntegerv(GLenum pname, GLint *data); /* SB_EMULATE glGetIntegerv sb_hook_glGetIntegerv : GL_VERSION_1_1 */
void sb_hook_glGetFloatv(GLenum pname, GLfloat *data); /* SB_EMULATE glGetFloatv sb_hook_glGetFloatv : GL_VERSION_1_1 */
void sb_hook_glGetDoublev(GLenum pname, GLdouble *data); /* SB_EMULATE glGetDoublev sb_hook_glGetDoublev : GL_VERSION_1_1 */
void sb_hook_glGetBooleanv(GLenum pname, GLboolean *data); /* SB_EMULATE glGetBooleanv sb_hook_glGetBooleanv : GL_VERSION_1_1 */
void sb_hook_glTexImage1D(GLenum target, GLint level, GLint internalformat, GLsizei width, GLint border, GLenum format, GLenum type, const void *pixels); /* SB_EMULATE glTexImage1D sb_hook_glTexImage1D : GL_VERSION_1_1 */
void sb_hook_glTexImage3D(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height, GLsizei depth, GLint border, GLenum format, GLenum type, const void *pixels); /* SB_EMULATE glTexImage3D sb_hook_glTexImage3D : GL_VERSION_1_2 */
void sb_hook_glTexSubImage1D(GLenum target, GLint level, GLint xoffset, GLsizei width, GLenum format, GLenum type, const void *pixels); /* SB_EMULATE glTexSubImage1D sb_hook_glTexSubImage1D : GL_VERSION_1_1 */
void sb_hook_glTexSubImage3D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint zoffset, GLsizei width, GLsizei height, GLsizei depth, GLenum format, GLenum type, const void *pixels); /* SB_EMULATE glTexSubImage3D sb_hook_glTexSubImage3D : GL_VERSION_1_2 */
void sb_hook_glReadPixels(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, void *pixels); /* SB_EMULATE glReadPixels sb_hook_glReadPixels : GL_VERSION_1_1 */
void sb_hook_glDrawPixels(GLsizei width, GLsizei height, GLenum format, GLenum type, const void *pixels); /* SB_EMULATE glDrawPixels sb_hook_glDrawPixels : GL_VERSION_1_1 */
void sb_hook_glGetTexImage(GLenum target, GLint level, GLenum format, GLenum type, void *pixels); /* SB_EMULATE glGetTexImage sb_hook_glGetTexImage : GL_VERSION_1_1 */
const GLubyte *sb_hook_glGetString(GLenum name); /* SB_EMULATE glGetString sb_hook_glGetString : GL_VERSION_1_1 */
void sb_hook_glBegin(GLenum mode); /* SB_EMULATE glBegin sb_hook_glBegin : GL_VERSION_1_1 */
void sb_hook_glEnd(void); /* SB_EMULATE glEnd sb_hook_glEnd : GL_VERSION_1_1 */
void sb_hook_glTexParameteri(GLenum target, GLenum pname, GLint param); /* SB_EMULATE glTexParameteri sb_hook_glTexParameteri : GL_VERSION_1_1 */
void sb_hook_glTexParameterf(GLenum target, GLenum pname, GLfloat param); /* SB_EMULATE glTexParameterf sb_hook_glTexParameterf : GL_VERSION_1_1 */
void sb_hook_glTexParameteriv(GLenum target, GLenum pname, const GLint *params); /* SB_EMULATE glTexParameteriv sb_hook_glTexParameteriv : GL_VERSION_1_1 */
void sb_hook_glTexParameterfv(GLenum target, GLenum pname, const GLfloat *params); /* SB_EMULATE glTexParameterfv sb_hook_glTexParameterfv : GL_VERSION_1_1 */
void sb_hook_glGetTexParameteriv(GLenum target, GLenum pname, GLint *params); /* SB_EMULATE glGetTexParameteriv sb_hook_glGetTexParameteriv : GL_VERSION_1_1 */
void sb_hook_glGetTexParameterfv(GLenum target, GLenum pname, GLfloat *params); /* SB_EMULATE glGetTexParameterfv sb_hook_glGetTexParameterfv : GL_VERSION_1_1 */
void sb_emul_glTextureRangeAPPLE(GLenum target, GLsizei length, const void *pointer); /* SB_EMULATE glTextureRangeAPPLE sb_emul_glTextureRangeAPPLE : GL_VERSION_1_1 */
void sb_emul_glGetTexParameterPointervAPPLE(GLenum target, GLenum pname, void **params); /* SB_EMULATE glGetTexParameterPointervAPPLE sb_emul_glGetTexParameterPointervAPPLE : GL_VERSION_1_1 */
void sb_hook_glHint(GLenum target, GLenum mode); /* SB_EMULATE glHint sb_hook_glHint : GL_VERSION_1_1 */
/* draw/clear/copy hooks: mark IOSurface-bound textures attached to the bound draw FBO as GPU-dirty (cgl_iosurface.c) */
void sb_hook_glClear(GLbitfield mask); /* SB_EMULATE glClear sb_hook_glClear : GL_VERSION_1_1 */
void sb_hook_glDrawArrays(GLenum mode, GLint first, GLsizei count); /* SB_EMULATE glDrawArrays sb_hook_glDrawArrays : GL_VERSION_1_1 */
void sb_hook_glDrawElements(GLenum mode, GLsizei count, GLenum type, const void *indices); /* SB_EMULATE glDrawElements sb_hook_glDrawElements : GL_VERSION_1_1 */
void sb_hook_glDrawRangeElements(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type, const void *indices); /* SB_EMULATE glDrawRangeElements sb_hook_glDrawRangeElements : GL_VERSION_1_2 */
void sb_hook_glCopyPixels(GLint x, GLint y, GLsizei width, GLsizei height, GLenum type); /* SB_EMULATE glCopyPixels sb_hook_glCopyPixels : GL_VERSION_1_1 */
void sb_hook_glRectf(GLfloat x1, GLfloat y1, GLfloat x2, GLfloat y2); /* SB_EMULATE glRectf sb_hook_glRectf : GL_VERSION_1_1 */
void sb_hook_glRecti(GLint x1, GLint y1, GLint x2, GLint y2); /* SB_EMULATE glRecti sb_hook_glRecti : GL_VERSION_1_1 */
void sb_hook_glBlitFramebufferEXT(GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0, GLint dx1, GLint dy1, GLbitfield mask, GLenum filter); /* SB_EMULATE glBlitFramebufferEXT sb_hook_glBlitFramebufferEXT : GL_EXT_framebuffer_blit, GL_VERSION_3_0 */
/* zero-initialised new storage (zero_init.c) */
void sb_zero_after_teximage(GLenum target, GLint level, const void *pixels);
void sb_hook_glTexStorage1D(GLenum target, GLsizei levels, GLenum internalformat, GLsizei width); /* SB_EMULATE glTexStorage1D sb_hook_glTexStorage1D : GL_VERSION_4_2 */
void sb_hook_glTexStorage2D(GLenum target, GLsizei levels, GLenum internalformat, GLsizei width, GLsizei height); /* SB_EMULATE glTexStorage2D sb_hook_glTexStorage2D : GL_VERSION_4_2 */
void sb_hook_glTexStorage3D(GLenum target, GLsizei levels, GLenum internalformat, GLsizei width, GLsizei height, GLsizei depth); /* SB_EMULATE glTexStorage3D sb_hook_glTexStorage3D : GL_VERSION_4_2 */
void sb_hook_glCompressedTexImage1D(GLenum target, GLint level, GLenum internalformat, GLsizei width, GLint border, GLsizei imageSize, const void *data); /* SB_EMULATE glCompressedTexImage1D sb_hook_glCompressedTexImage1D : GL_VERSION_1_3 */
void sb_hook_glCompressedTexImage2D(GLenum target, GLint level, GLenum internalformat, GLsizei width, GLsizei height, GLint border, GLsizei imageSize, const void *data); /* SB_EMULATE glCompressedTexImage2D sb_hook_glCompressedTexImage2D : GL_VERSION_1_3 */
void sb_hook_glCompressedTexImage3D(GLenum target, GLint level, GLenum internalformat, GLsizei width, GLsizei height, GLsizei depth, GLint border, GLsizei imageSize, const void *data); /* SB_EMULATE glCompressedTexImage3D sb_hook_glCompressedTexImage3D : GL_VERSION_1_3 */
void sb_hook_glBufferData(GLenum target, GLsizeiptr size, const void *data, GLenum usage); /* SB_EMULATE glBufferData sb_hook_glBufferData : GL_VERSION_1_5 */
void sb_hook_glRenderbufferStorageEXT(GLenum target, GLenum internalformat, GLsizei width, GLsizei height); /* SB_EMULATE glRenderbufferStorageEXT sb_hook_glRenderbufferStorageEXT : GL_EXT_framebuffer_object, GL_VERSION_3_0 */
void sb_hook_glRenderbufferStorageMultisampleEXT(GLenum target, GLsizei samples, GLenum internalformat, GLsizei width, GLsizei height); /* SB_EMULATE glRenderbufferStorageMultisampleEXT sb_hook_glRenderbufferStorageMultisampleEXT : GL_EXT_framebuffer_multisample, GL_VERSION_3_0 */
void sb_hook_glBindFramebufferEXT(GLenum target, GLuint framebuffer); /* SB_EMULATE glBindFramebufferEXT sb_hook_glBindFramebufferEXT : GL_EXT_framebuffer_object, GL_VERSION_3_0 */
void sb_hook_glBindFramebuffer(GLenum target, GLuint framebuffer); /* SB_EMULATE glBindFramebuffer sb_hook_glBindFramebuffer : GL_VERSION_3_0 */
void sb_hook_glGenFramebuffersEXT(GLsizei n, GLuint *framebuffers); /* SB_EMULATE glGenFramebuffersEXT sb_hook_glGenFramebuffersEXT : GL_EXT_framebuffer_object, GL_VERSION_3_0 */
void sb_hook_glGenFramebuffers(GLsizei n, GLuint *framebuffers); /* SB_EMULATE glGenFramebuffers sb_hook_glGenFramebuffers : GL_VERSION_3_0 */
void sb_hook_glFramebufferRenderbufferEXT(GLenum target, GLenum attachment, GLenum renderbuffertarget, GLuint renderbuffer); /* SB_EMULATE glFramebufferRenderbufferEXT sb_hook_glFramebufferRenderbufferEXT : GL_EXT_framebuffer_object, GL_VERSION_3_0 */
void sb_hook_glFramebufferRenderbuffer(GLenum target, GLenum attachment, GLenum renderbuffertarget, GLuint renderbuffer); /* SB_EMULATE glFramebufferRenderbuffer sb_hook_glFramebufferRenderbuffer : GL_VERSION_3_0 */
void sb_hook_glFramebufferTexture(GLenum target, GLenum attachment, GLuint texture, GLint level); /* SB_EMULATE glFramebufferTexture sb_hook_glFramebufferTexture : GL_VERSION_3_2 */
#ifdef __cplusplus
}
#endif
#endif
