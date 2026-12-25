# Show a full-size GL window that presents buffers it never draws into (stale-memory check): python nodraw.py [seconds]
import sys, time
from AppKit import *
app = NSApplication.sharedApplication()
pf = NSOpenGLPixelFormat.alloc().initWithAttributes_([NSOpenGLPFAAccelerated, NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 32, 0])
frame = NSScreen.mainScreen().frame()
win = NSWindow.alloc().initWithContentRect_styleMask_backing_defer_(frame, 0, NSBackingStoreBuffered, False)
win.setLevel_(1000); view = NSView.alloc().initWithFrame_(((0, 0), frame.size)); win.setContentView_(view); win.orderFrontRegardless()
ctx = NSOpenGLContext.alloc().initWithFormat_shareContext_(pf, None); ctx.setView_(view); ctx.makeCurrentContext()
end = time.time() + float(sys.argv[1] if len(sys.argv) > 1 else 8)
while time.time() < end:
    ctx.flushBuffer(); time.sleep(0.05)
