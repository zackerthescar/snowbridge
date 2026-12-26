/* One IOSurface seen through several textures: a partial upload or copy must keep both the new pixels and everything around them. */
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/CGLIOSurface.h>
#include <IOSurface/IOSurface.h>
#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#define W 64
#define H 48
static int checks, fails;
#define CHECK(x) do { ++checks; if (!(x)) { ++fails; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x); } } while (0)
static IOSurfaceRef surface(void)
{
    CFMutableDictionaryRef d = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    int v[4] = { W, H, 4, 0x42475241 }; CFStringRef k[4] = { kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement, kIOSurfacePixelFormat };
    for (int i = 0; i < 4; ++i) { CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &v[i]); CFDictionarySetValue(d, k[i], n); CFRelease(n); }
    IOSurfaceRef s = IOSurfaceCreate(d); CFRelease(d); return s;
}
static CGLContextObj ctx;
static GLuint import(IOSurfaceRef s, GLenum internal)
{
    GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_RECTANGLE_ARB, t);
    CHECK(CGLTexImageIOSurface2D(ctx, GL_TEXTURE_RECTANGLE_ARB, internal, W, H, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, s, 0) == kCGLNoError);
    return t;
}
static void put(GLuint t, int x, int y, int w, int h, uint32_t c)
{
    static uint32_t p[W * H]; for (int i = 0; i < w * h; ++i) p[i] = c;
    glBindTexture(GL_TEXTURE_RECTANGLE_ARB, t);
    glTexSubImage2D(GL_TEXTURE_RECTANGLE_ARB, 0, x, y, w, h, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, p);
}
static uint32_t mem(IOSurfaceRef s, int x, int y)
{
    CHECK(IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL) == 0);
    uint32_t v = *(uint32_t *)((char *)IOSurfaceGetBaseAddress(s) + y * IOSurfaceGetBytesPerRow(s) + x * 4);
    IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL); return v;
}
static uint32_t tex(GLuint t, int x, int y)
{
    static uint32_t p[W * H]; glBindTexture(GL_TEXTURE_RECTANGLE_ARB, t);
    glGetTexImage(GL_TEXTURE_RECTANGLE_ARB, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, p); return p[y * W + x];
}
#define RED 0xffff0000u
#define BLUE 0xff0000ffu
#define GREEN 0xff00ff00u
int main(void)
{
    CGLPixelFormatAttribute at[] = { kCGLPFAAccelerated, kCGLPFAColorSize, 24, 0 }; CGLPixelFormatObj pf = NULL; GLint n = 0;
    CHECK(CGLChoosePixelFormat(at, &pf, &n) == kCGLNoError && pf); CHECK(CGLCreateContext(pf, NULL, &ctx) == kCGLNoError); CGLSetCurrentContext(ctx);
    for (int fmt = 0; fmt < 2; ++fmt) for (int synced = 0; synced < 2; ++synced) {
        printf("reader format %s, first writer %s\n", fmt ? "GL_RGBA" : "GL_RGBA8", synced ? "already read back" : "not read back");
        IOSurfaceRef s = surface(); GLuint a = import(s, GL_RGBA8), b = import(s, fmt ? GL_RGBA : GL_RGBA8);
        put(a, 0, 0, W, H, RED); if (synced) CHECK(mem(s, 5, 5) == RED);
        put(b, 8, 8, 16, 16, BLUE);                          /* partial upload through another texture */
        CHECK(tex(b, 10, 10) == BLUE); CHECK(tex(b, 40, 40) == RED);
        CHECK(tex(a, 10, 10) == BLUE); CHECK(tex(a, 40, 40) == RED);
        CHECK(mem(s, 10, 10) == BLUE); CHECK(mem(s, 40, 40) == RED);
        put(a, 12, 12, 4, 4, GREEN);                         /* and back again */
        CHECK(tex(b, 13, 13) == GREEN); CHECK(tex(b, 9, 9) == BLUE); CHECK(mem(s, 13, 13) == GREEN); CHECK(mem(s, 9, 9) == BLUE);
        put(b, 30, 30, 4, 4, GREEN); glDeleteTextures(1, &b); /* deleting the newest texture must not lose its pixels */
        CHECK(mem(s, 31, 31) == GREEN); CHECK(tex(a, 31, 31) == GREEN); CHECK(mem(s, 13, 13) == GREEN);
        CHECK(IOSurfaceLock(s, 0, NULL) == 0); *(uint32_t *)IOSurfaceGetBaseAddress(s) = BLUE; IOSurfaceUnlock(s, 0, NULL);
        CHECK(tex(a, 0, 0) == BLUE); CHECK(tex(a, 31, 31) == GREEN);
        glDeleteTextures(1, &a); CFRelease(s);
    }
    for (int fmt = 0; fmt < 2; ++fmt) for (int shared = 0; shared < 2; ++shared) {
        printf("texture moved to another surface, format %s, contents %s\n", fmt ? "GL_RGBA" : "GL_RGBA8", shared ? "already copied to a second texture" : "only in this texture");
        IOSurfaceRef s = surface(), o = surface(); GLuint a = import(s, GL_RGBA8), b = import(s, fmt ? GL_RGBA : GL_RGBA8);
        put(a, 0, 0, W, H, RED); if (shared) CHECK(tex(b, 5, 5) == RED);
        glBindTexture(GL_TEXTURE_RECTANGLE_ARB, a);
        CHECK(CGLTexImageIOSurface2D(ctx, GL_TEXTURE_RECTANGLE_ARB, GL_RGBA8, W, H, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, o, 0) == kCGLNoError);
        CHECK(mem(s, 5, 5) == RED); CHECK(tex(b, 5, 5) == RED); CHECK(mem(o, 5, 5) == 0); CHECK(tex(a, 5, 5) == 0);
        glDeleteTextures(1, &a); glDeleteTextures(1, &b); CFRelease(s); CFRelease(o);
    }
    for (int shared = 0; shared < 2; ++shared) {
        printf("context closed, contents %s\n", shared ? "already copied to a second texture" : "only in one texture");
        IOSurfaceRef s = surface(); CGLContextObj main_ctx = ctx, c2 = NULL;
        CHECK(CGLCreateContext(pf, NULL, &c2) == kCGLNoError); CGLSetCurrentContext(c2); ctx = c2;
        GLuint a = import(s, GL_RGBA8), b = import(s, GL_RGBA8); put(a, 0, 0, W, H, RED); if (shared) CHECK(tex(b, 5, 5) == RED);
        glFlush(); CGLSetCurrentContext(NULL); CGLDestroyContext(c2); ctx = main_ctx; CGLSetCurrentContext(ctx);
        CHECK(mem(s, 5, 5) == RED); CFRelease(s);
    }
    for (int fmt = 0; fmt < 2; ++fmt) {
        printf("re-import of a texture that stays bound, format %s\n", fmt ? "GL_RGBA" : "GL_RGBA8");
        IOSurfaceRef s = surface(); GLuint a = import(s, GL_RGBA8); put(a, 0, 0, W, H, RED);
        glActiveTexture(GL_TEXTURE1); GLenum in = fmt ? GL_RGBA : GL_RGBA8; GLuint b = import(s, in); static uint32_t p[W * H];
        glActiveTexture(GL_TEXTURE0); put(a, 8, 8, 16, 16, BLUE); glActiveTexture(GL_TEXTURE1);
        CHECK(CGLTexImageIOSurface2D(ctx, GL_TEXTURE_RECTANGLE_ARB, in, W, H, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, s, 0) == kCGLNoError);
        glGetTexImage(GL_TEXTURE_RECTANGLE_ARB, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, p); CHECK(p[10 * W + 10] == BLUE); CHECK(p[40 * W + 40] == RED);
        glBindTexture(GL_TEXTURE_RECTANGLE_ARB, 0); glActiveTexture(GL_TEXTURE0); glDeleteTextures(1, &a); glDeleteTextures(1, &b); CFRelease(s);
    }
    CHECK(glGetError() == 0);
    printf("%d checks, %d failed\n", checks, fails); return fails != 0;
}
