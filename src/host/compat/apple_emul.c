/* SnowBridge compat: APPLE-extension entry points emulated on ARB/core equivalents.
 * Every emulation here is a faithful mapping, not a no-op: anything that cannot be mapped faithfully is left
 * unavailable (see sb-gl-apple.h) and therefore never advertised to the guest. */
#include <GL/gl.h>
#include <GL/glext.h>

/* GL_APPLE_vertex_array_object == GL_ARB_vertex_array_object (names, bind-creates, state set). */
void sb_emul_glBindVertexArrayAPPLE(GLuint a) { glBindVertexArray(a); }
void sb_emul_glDeleteVertexArraysAPPLE(GLsizei n, const GLuint *a) { glDeleteVertexArrays(n, a); }
void sb_emul_glGenVertexArraysAPPLE(GLsizei n, GLuint *a) { glGenVertexArrays(n, a); }
GLboolean sb_emul_glIsVertexArrayAPPLE(GLuint a) { return glIsVertexArray(a); }
/* GL_APPLE_flush_buffer_range's FlushMappedBufferRangeAPPLE == glFlushMappedBufferRange(target, offset, length)
 * for buffers mapped with MAP_FLUSH_EXPLICIT. */
void sb_emul_glFlushMappedBufferRangeAPPLE(GLenum t, GLintptr o, GLsizeiptr s) { glFlushMappedBufferRange(t, o, s); }
/* GL_APPLE_flush_render: flush/finish the render without a swap. */
void sb_emul_glFlushRenderAPPLE(void) { glFlush(); }
void sb_emul_glFinishRenderAPPLE(void) { glFinish(); }
