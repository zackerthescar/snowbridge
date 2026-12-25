# Run a Quartz Composer composition with QCRenderer in a window and report what each frame contains (guest, /usr/bin/python).
# usage: python qcrender.py composition.qtz [frames]   env: QC_NORECOVERY=1, CIWAIT=seconds (print PID and wait for a tracer)
import ctypes, os, sys, time, objc
from Foundation import *
from AppKit import *
from Quartz import QCRenderer
GL = ctypes.CDLL('/System/Library/Frameworks/OpenGL.framework/OpenGL')
glViewport, glReadPixels, glGetError = GL.glViewport, GL.glReadPixels, GL.glGetError
GL_RGBA, GL_UNSIGNED_BYTE = 0x1908, 0x1401

path = sys.argv[1]
frames = int(sys.argv[2]) if len(sys.argv) > 2 else 60
app = NSApplication.sharedApplication()
attrs = [NSOpenGLPFAAccelerated, NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 32, NSOpenGLPFADepthSize, 24]
if os.environ.get('QC_NORECOVERY'):
    attrs.append(72)
pf = NSOpenGLPixelFormat.alloc().initWithAttributes_(attrs + [0])
W, H = 640, 400
win = NSWindow.alloc().initWithContentRect_styleMask_backing_defer_(((100, 100), (W, H)), 0, NSBackingStoreBuffered, False)
win.setLevel_(1000)
view = NSView.alloc().initWithFrame_(((0, 0), (W, H)))
win.setContentView_(view)
win.orderFrontRegardless()
ctx = NSOpenGLContext.alloc().initWithFormat_shareContext_(pf, None)
ctx.setView_(view)
ctx.makeCurrentContext()
if os.environ.get('CIWAIT'):
    print "PID", os.getpid(); sys.stdout.flush(); time.sleep(float(os.environ['CIWAIT']))
r = QCRenderer.alloc().initWithCGLContext_pixelFormat_colorSpace_composition_
from Quartz import QCComposition, CGColorSpaceCreateWithName, kCGColorSpaceGenericRGB
r = QCRenderer.alloc().initWithCGLContext_pixelFormat_colorSpace_composition_(
    ctx.CGLContextObj(), pf.CGLPixelFormatObj(), CGColorSpaceCreateWithName(kCGColorSpaceGenericRGB), QCComposition.compositionWithFile_(path))
print "renderer", r is not None
buf = (ctypes.c_ubyte * (W * H * 4))()
t0 = time.time()
for i in range(frames):
    ctx.makeCurrentContext()
    glViewport(0, 0, W, H)
    ok = r.renderAtTime_arguments_(i / 20.0, None)
    if i % 10 == 9 or i < 2:
        glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, buf)
        n = lit = 0; tot = 0
        for k in range(0, W * H * 4, 4 * 97):
            v = buf[k] + buf[k + 1] + buf[k + 2]; tot += v; n += 1; lit += v > 12
        print "frame %d ok=%d lit=%.1f%% mean=%.1f alpha=%d glerr=0x%x" % (i, ok, 100.0 * lit / n, tot / 3.0 / n, buf[3], glGetError())
        sys.stdout.flush()
    ctx.flushBuffer()
print "DONE %.1f fps" % (frames / (time.time() - t0))
