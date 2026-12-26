/* framemark window W H | full  VSYNC SECONDS [HOST PORT]
 * Draws an increasing frame number as a bar code (see sb-present-probe.h) at the top and bottom left of its content, as
 * fast as it can or at the display's pace (VSYNC 1).  Just before each swap it sends the number to the host over UDP, so
 * the host can time swap -> scanout with its own clock.  Window content starts at screen (64,64); full screen at (0,0). */
#import <Cocoa/Cocoa.h>
#import <OpenGL/gl.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>

#define CELL 8
#define CELLS 25

static double now(void) { struct timeval t; gettimeofday(&t, 0); return t.tv_sec + t.tv_usec / 1e6; }

static void code(uint32_t n, int y)
{
    uint32_t bits = 0xbu << 21 | (n & 0xfffff) << 1 | (__builtin_parity(n & 0xfffff) & 1);
    for (int i = 0; i < CELLS; ++i) {
        float v = bits >> (CELLS - 1 - i) & 1;
        glScissor(i * CELL, y, CELL, CELL); glClearColor(v, v, v, 1); glClear(GL_COLOR_BUFFER_BIT);
    }
}

int main(int argc, char **argv)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    int full = argc > 1 && !strcmp(argv[1], "full"), at = full ? 2 : 4;
    if (argc < at + 2) { fprintf(stderr, "usage: framemark window W H|full VSYNC SECONDS [HOST PORT]\n"); return 2; }
    GLint vsync = atoi(argv[at]); double seconds = atof(argv[at + 1]);
    [NSApplication sharedApplication];
    NSRect screen = [[NSScreen mainScreen] frame];
    int W = full ? (int)screen.size.width : atoi(argv[2]), H = full ? (int)screen.size.height : atoi(argv[3]);
    NSRect r = full ? screen : NSMakeRect(64, screen.size.height - 64 - H, W, H);
    NSWindow *win = [[NSWindow alloc] initWithContentRect:r styleMask:NSBorderlessWindowMask backing:NSBackingStoreBuffered defer:NO];
    [win setLevel:full ? NSScreenSaverWindowLevel : NSStatusWindowLevel];
    NSView *view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, W, H)];
    [win setContentView:view]; [win orderFrontRegardless];
    NSOpenGLPixelFormatAttribute a[] = { NSOpenGLPFAAccelerated, NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 32, 0 };
    NSOpenGLPixelFormat *pf = [[NSOpenGLPixelFormat alloc] initWithAttributes:a];
    NSOpenGLContext *ctx = [[NSOpenGLContext alloc] initWithFormat:pf shareContext:nil];
    [ctx setView:view]; [ctx makeCurrentContext];
    [ctx setValues:&vsync forParameter:NSOpenGLCPSwapInterval];
    int sock = -1; struct sockaddr_in host;
    if (argc > at + 3) {
        sock = socket(AF_INET, SOCK_DGRAM, 0); memset(&host, 0, sizeof host); host.sin_family = AF_INET;
        host.sin_addr.s_addr = inet_addr(argv[at + 2]); host.sin_port = htons(atoi(argv[at + 3]));
    }
    printf("framemark %d-bit %dx%d %s vsync=%d renderer=%s\n", (int)sizeof(void *) * 8, W, H, full ? "full" : "window", vsync, glGetString(GL_RENDERER));
    fflush(stdout);
    glViewport(0, 0, W, H);
    double start = now(), end = start + seconds; uint32_t n = 0;
    while (now() < end) {
        ++n;
        glDisable(GL_SCISSOR_TEST); glClearColor(0.2f, 0.2f + 0.4f * (n % 2), 0.4f, 1); glClear(GL_COLOR_BUFFER_BIT);
        glEnable(GL_SCISSOR_TEST);
        glScissor((n * 8) % (W > 16 ? W - 16 : 1), 0, 16, H); glClearColor(1, 1, 0, 1); glClear(GL_COLOR_BUFFER_BIT);  /* moving bar */
        code(n, H - CELL); code(n, 0);
        if (sock >= 0) { uint32_t m[2] = { htonl(0x53424650), htonl(n) }; sendto(sock, m, sizeof m, 0, (struct sockaddr *)&host, sizeof host); }
        [ctx flushBuffer];
        if (n % 32 == 0) while (CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0, true) == kCFRunLoopRunHandledSource) ;
    }
    printf("DONE frames=%u seconds=%.2f rendered_fps=%.1f glerror=0x%x\n", n, now() - start, n / (now() - start), glGetError());
    [pool release];
    return 0;
}
