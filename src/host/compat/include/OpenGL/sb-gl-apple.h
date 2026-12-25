/* Apple-only enumerants and entry points that Mesa's registry headers (glext.h) do not carry.
 * Entries here are declared like glext.h's and tagged with the extension that would provide them; they are
 * reached through eglGetProcAddress like any other extension function, and the runtime reports them
 * unsupported (never advertised to the guest) because no Linux driver implements them. */
#ifndef SB_GL_APPLE_H
#define SB_GL_APPLE_H
#ifndef APIENTRY
#define APIENTRY
#endif
#ifndef GL_APPLE_vertex_point_size
#define GL_POINT_SIZE_ARRAY_APPLE 0x8B9C
#define GL_POINT_SIZE_ARRAY_TYPE_APPLE 0x8B9D
#define GL_POINT_SIZE_ARRAY_STRIDE_APPLE 0x8B9E
#define GL_POINT_SIZE_ARRAY_POINTER_APPLE 0x8B9F
#define GL_POINT_SIZE_ARRAY_BUFFER_BINDING_APPLE 0x8B9F
GLAPI void APIENTRY glPointSizePointerAPPLE (GLenum type, GLsizei stride, const void *pointer); /* SB_REQUIRES GL_APPLE_vertex_point_size */
GLAPI void APIENTRY glVertexPointSizefAPPLE (GLfloat size); /* SB_REQUIRES GL_APPLE_vertex_point_size */
#endif
#endif

/* ---- APPLE extensions that are emulated on top of ARB/core equivalents (apple_emul.c) ---- */
#ifdef __cplusplus
extern "C" {
#endif
void sb_emul_glBindVertexArrayAPPLE(GLuint array);          /* SB_EMULATE glBindVertexArrayAPPLE sb_emul_glBindVertexArrayAPPLE : GL_VERSION_3_0, GL_ARB_vertex_array_object */
void sb_emul_glDeleteVertexArraysAPPLE(GLsizei n, const GLuint *arrays); /* SB_EMULATE glDeleteVertexArraysAPPLE sb_emul_glDeleteVertexArraysAPPLE : GL_VERSION_3_0, GL_ARB_vertex_array_object */
void sb_emul_glGenVertexArraysAPPLE(GLsizei n, GLuint *arrays); /* SB_EMULATE glGenVertexArraysAPPLE sb_emul_glGenVertexArraysAPPLE : GL_VERSION_3_0, GL_ARB_vertex_array_object */
GLboolean sb_emul_glIsVertexArrayAPPLE(GLuint array);       /* SB_EMULATE glIsVertexArrayAPPLE sb_emul_glIsVertexArrayAPPLE : GL_VERSION_3_0, GL_ARB_vertex_array_object */
void sb_emul_glFlushMappedBufferRangeAPPLE(GLenum target, GLintptr offset, GLsizeiptr size); /* SB_EMULATE glFlushMappedBufferRangeAPPLE sb_emul_glFlushMappedBufferRangeAPPLE : GL_VERSION_3_0, GL_ARB_map_buffer_range */
void sb_emul_glFlushRenderAPPLE(void);                      /* SB_EMULATE glFlushRenderAPPLE sb_emul_glFlushRenderAPPLE : GL_VERSION_1_1 */
void sb_emul_glFinishRenderAPPLE(void);                     /* SB_EMULATE glFinishRenderAPPLE sb_emul_glFinishRenderAPPLE : GL_VERSION_1_1 */
#ifdef __cplusplus
}
#endif
