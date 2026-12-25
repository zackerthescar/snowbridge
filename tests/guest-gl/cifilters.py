# Guest (Mac OS X python 2.6 + PyObjC): render Core Image filters on the GPU (CGL FBO) and with CI's software
# renderer, print the mean/max absolute difference per filter in 8-bit levels (RGB).  Input and outputs are all
# device RGB.  Usage: python cifilters.py [outdir [filter...]]   (writes PPMs of filters with mean diff > 1)
import sys, ctypes, time, array, itertools, operator, objc
from Foundation import *
from AppKit import *
from Quartz import *
_qc = NSBundle.bundleWithPath_('/System/Library/Frameworks/QuartzCore.framework')
objc.loadBundleVariables(_qc, globals(), [(n, '@') for n in ('kCIContextWorkingColorSpace', 'kCIContextOutputColorSpace', 'kCIContextUseSoftwareRenderer', 'kCIInputImageKey')])
objc.loadBundleVariables(_qc, globals(), [('kCIFormatARGB8', 'i')])
GL = ctypes.cdll.LoadLibrary('/System/Library/Frameworks/OpenGL.framework/OpenGL')
GL.glOrtho.argtypes = [ctypes.c_double] * 6
GL.glClearColor.argtypes = [ctypes.c_float] * 4
GL.glReadPixels.argtypes = [ctypes.c_int] * 4 + [ctypes.c_uint, ctypes.c_uint, ctypes.c_void_p]
W = H = 512
out = len(sys.argv) > 1 and sys.argv[1] or '.'
app = NSApplication.sharedApplication()
rect = CGRectMake(0, 0, W, H)

import os
attrs = [NSOpenGLPFAAccelerated, NSOpenGLPFAColorSize, 32, NSOpenGLPFAAlphaSize, 8]
if os.environ.get('CI_NORECOVERY'):   # one virtual screen: no software recovery renderer in the pixel format
    attrs.append(72)   # NSOpenGLPFANoRecovery
pf = NSOpenGLPixelFormat.alloc().initWithAttributes_(attrs + [0])
glc = NSOpenGLContext.alloc().initWithFormat_shareContext_(pf, None)
glc.makeCurrentContext()
GL.glGetString.restype = ctypes.c_char_p
print "GL_RENDERER:", GL.glGetString(0x1F01)
fbo = ctypes.c_uint(); rb = ctypes.c_uint()
GL.glGenFramebuffersEXT(1, ctypes.byref(fbo)); GL.glBindFramebufferEXT(0x8D40, fbo)
GL.glGenRenderbuffersEXT(1, ctypes.byref(rb)); GL.glBindRenderbufferEXT(0x8D41, rb)
GL.glRenderbufferStorageEXT(0x8D41, 0x8058, W, H); GL.glFramebufferRenderbufferEXT(0x8D40, 0x8CE0, 0x8D41, rb)
GL.glViewport(0, 0, W, H); GL.glMatrixMode(0x1701); GL.glLoadIdentity(); GL.glOrtho(0, W, 0, H, -1, 1)
GL.glMatrixMode(0x1700); GL.glLoadIdentity()
dev = CGColorSpaceCreateDeviceRGB()
# same device colour space for input and both outputs; default working space in both contexts
gpu = CIContext.contextWithCGLContext_pixelFormat_colorSpace_options_(glc.CGLContextObj(), pf.CGLPixelFormatObj(), dev, None)

cg = CGBitmapContextCreate(None, W, H, 8, W * 4, CGColorSpaceCreateDeviceRGB(), kCGImageAlphaPremultipliedLast)
sw = CIContext.contextWithCGContext_options_(cg, {kCIContextUseSoftwareRenderer: True})

# synthetic input: gradients, a checkerboard and discs, opaque
px = array.array('B', [0]) * (W * H * 4)
for y in xrange(H):
    for x in xrange(W):
        i = (y * W + x) * 4
        r, g, b = x >> 1, y >> 1, 255 - ((x + y) >> 2)
        if ((x >> 5) + (y >> 5)) & 1: r, g = 255 - r, g >> 1
        if (x - 160) ** 2 + (y - 200) ** 2 < 80 * 80: r, g, b = 250, 220, 30
        if (x - 360) ** 2 + (y - 340) ** 2 < 100 * 100: r, g, b = 20, (x ^ y) & 255, 200
        px[i] = 255; px[i + 1] = r; px[i + 2] = g; px[i + 3] = b
data = NSData.dataWithBytes_length_(px.tostring(), len(px))
src = CIImage.imageWithBitmapData_bytesPerRow_size_format_colorSpace_(data, W * 4, CGSizeMake(W, H), kCIFormatARGB8, CGColorSpaceCreateDeviceRGB())
V = CIVector.vectorWithX_Y_
C = V(256, 256)
col = CIColor.colorWithRed_green_blue_
def v4(a, b, c, d): return CIVector.vectorWithX_Y_Z_W_(a, b, c, d)
second = src.imageByApplyingTransform_(NSAffineTransform.transform().transformStruct()) if False else None
FILTERS = [
 ('CIColorControls', dict(inputSaturation=1.6, inputBrightness=0.05, inputContrast=1.2)),
 ('CIColorMatrix', dict(inputRVector=v4(0, 1, 0, 0), inputGVector=v4(0, 0, 1, 0), inputBVector=v4(1, 0, 0, 0))),
 ('CIColorInvert', {}), ('CIColorMonochrome', dict(inputColor=col(0.6, 0.45, 0.3), inputIntensity=1.0)),
 ('CISepiaTone', dict(inputIntensity=0.9)), ('CIExposureAdjust', dict(inputEV=0.7)), ('CIGammaAdjust', dict(inputPower=0.6)),
 ('CIHueAdjust', dict(inputAngle=2.0)), ('CIWhitePointAdjust', dict(inputColor=col(0.9, 1.0, 0.8))),
 ('CIFalseColor', {}), ('CIMaximumComponent', {}), ('CIMinimumComponent', {}), ('CIColorPosterize', dict(inputLevels=6.0)),
 ('CIGaussianBlur', dict(inputRadius=8.0)), ('CIBoxBlur', dict(inputRadius=8.0)), ('CIDiscBlur', dict(inputRadius=8.0)),
 ('CIMotionBlur', dict(inputRadius=15.0, inputAngle=0.7)), ('CIZoomBlur', dict(inputAmount=20.0, inputCenter=C)),
 ('CISharpenLuminance', dict(inputSharpness=1.0)), ('CIUnsharpMask', dict(inputRadius=4.0, inputIntensity=0.8)),
 ('CIBloom', dict(inputRadius=10.0, inputIntensity=0.8)), ('CIGloom', dict(inputRadius=10.0, inputIntensity=0.8)),
 ('CIEdges', dict(inputIntensity=2.0)), ('CIEdgeWork', dict(inputRadius=3.0)), ('CIPixellate', dict(inputScale=12.0, inputCenter=C)),
 ('CICrystallize', dict(inputRadius=15.0, inputCenter=C)), ('CIPointillize', dict(inputRadius=10.0, inputCenter=C)),
 ('CIDotScreen', dict(inputCenter=C, inputWidth=8.0)), ('CILineScreen', dict(inputCenter=C, inputWidth=8.0)),
 ('CIKaleidoscope', dict(inputCount=6.0, inputCenter=C, inputAngle=0.4)),
 ('CITwirlDistortion', dict(inputCenter=C, inputRadius=200.0, inputAngle=2.5)),
 ('CIBumpDistortion', dict(inputCenter=C, inputRadius=200.0, inputScale=0.7)),
 ('CIPinchDistortion', dict(inputCenter=C, inputRadius=200.0, inputScale=0.6)),
 ('CIHoleDistortion', dict(inputCenter=C, inputRadius=80.0)),
 ('CIVortexDistortion', dict(inputCenter=C, inputRadius=200.0, inputAngle=20.0)),
 ('CITorusLensDistortion', dict(inputCenter=C, inputRadius=150.0, inputWidth=60.0, inputRefraction=1.6)),
 ('CICircleSplashDistortion', dict(inputCenter=C, inputRadius=100.0)),
 ('CIAffineClamp', {}), ('CIAffineTile', {}), ('CIPerspectiveTile', {}),
 ('CIGloom', dict(inputRadius=4.0, inputIntensity=0.5)),
]
glbuf = ctypes.create_string_buffer(W * H * 4)
def render_gpu(img):
    GL.glClearColor(0, 0, 0, 0); GL.glClear(0x4000)
    gpu.drawImage_inRect_fromRect_(img, rect, rect)
    GL.glFinish()
    GL.glReadPixels(0, 0, W, H, 0x1908, 0x1401, glbuf)
    a = array.array('B', glbuf.raw)
    # GL rows are bottom-up
    return array.array('B', ''.join([a[(H - 1 - y) * W * 4:(H - y) * W * 4].tostring() for y in xrange(H)]))
def render_sw(img):
    CGContextClearRect(cg, rect)
    sw.drawImage_inRect_fromRect_(img, rect, rect)
    CGContextFlush(cg)
    data = CGDataProviderCopyData(CGImageGetDataProvider(CGBitmapContextCreateImage(cg)))  # top-down RGBA
    return array.array('B', str(buffer(data)))
def ppm(path, a):
    f = open(path, 'wb'); f.write('P6 %d %d 255\n' % (W, H))
    rgb = array.array('B', [0]) * (W * H * 3)
    rgb[0::3] = a[0::4]; rgb[1::3] = a[1::4]; rgb[2::3] = a[2::4]
    f.write(rgb.tostring()); f.close()
total = []
only = sys.argv[2:]
import os
if os.environ.get('CIWAIT'):   # let a tracer attach: all GL libraries are loaded by now
    print "PID", os.getpid(); sys.stdout.flush(); time.sleep(float(os.environ['CIWAIT']))
if only:
    FILTERS = [dict([(k, (k, v)) for k, v in FILTERS])[x] for x in only]
for n, (name, kw) in enumerate(FILTERS):
    f = CIFilter.filterWithName_(name)
    if f is None:
        print "%-28s unavailable" % name; continue
    f.setDefaults(); f.setValue_forKey_(src, 'inputImage')
    for k, v in kw.items(): f.setValue_forKey_(v, k)
    img = f.valueForKey_('outputImage')
    pool = NSAutoreleasePool.alloc().init()
    t0 = time.time(); a = render_gpu(img); t1 = time.time(); b = render_sw(img); t2 = time.time()
    s = 0; mx = 0; big = 0
    for c in range(3):
        d = map(abs, map(operator.sub, a[c::4], b[c::4]))
        s += sum(d); mx = max(mx, max(d)); big += len([1 for q in d if q > 8])
    mean = s / float(W * H * 3)
    total.append(mean)
    la, lb = sum(a[0::4]) + sum(a[1::4]) + sum(a[2::4]), sum(b[0::4]) + sum(b[1::4]) + sum(b[2::4])
    print "%-28s mean %6.3f  max %3d  >8 levels %6.3f%%  brightness gpu %5.1f sw %5.1f  gpu %6.1f ms  sw %7.1f ms" % (name, mean, mx, big * 100.0 / (W * H * 3), la / float(W * H * 3), lb / float(W * H * 3), (t1 - t0) * 1000, (t2 - t1) * 1000)
    if la == 0 or lb == 0:
        print '  INVALID: empty render'
    if mean > 1.0:
        ppm('%s/%02d-%s-gpu.ppm' % (out, n, name), a); ppm('%s/%02d-%s-sw.ppm' % (out, n, name), b)
    sys.stdout.flush(); del pool
print "filters compared: %d, mean of means %.3f, worst mean %.3f, GL error 0x%x" % (len(total), sum(total) / len(total), max(total), GL.glGetError())
