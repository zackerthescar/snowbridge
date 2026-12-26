# guest (Mac OS X python 2.6): setmode.py W H -> prints "err width height quartz-extreme"
import sys
from ctypes import CDLL, c_void_p, c_uint32, c_long, c_size_t, c_int
cg = CDLL('/System/Library/Frameworks/ApplicationServices.framework/ApplicationServices')
cf = CDLL('/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation')
def fn(lib, name, res, *args):
    f = getattr(lib, name); f.restype = res; f.argtypes = list(args); return f
d = fn(cg, 'CGMainDisplayID', c_uint32)()
modes = fn(cg, 'CGDisplayCopyAllDisplayModes', c_void_p, c_uint32, c_void_p)(d, None)
count = fn(cf, 'CFArrayGetCount', c_long, c_void_p)(modes)
at = fn(cf, 'CFArrayGetValueAtIndex', c_void_p, c_void_p, c_long)
mw = fn(cg, 'CGDisplayModeGetWidth', c_size_t, c_void_p); mh = fn(cg, 'CGDisplayModeGetHeight', c_size_t, c_void_p)
found = [m for m in (at(modes, i) for i in range(count)) if mw(m) == int(sys.argv[1]) and mh(m) == int(sys.argv[2])]
from ctypes import byref
err = 'no-such-mode'
if found:
    # CGDisplaySetDisplayMode reverts when the process exits: commit a configuration for the login session instead
    config = c_void_p()
    fn(cg, 'CGBeginDisplayConfiguration', c_int, c_void_p)(byref(config))
    fn(cg, 'CGConfigureDisplayWithDisplayMode', c_int, c_void_p, c_uint32, c_void_p, c_void_p)(config, d, found[0], None)
    err = fn(cg, 'CGCompleteDisplayConfiguration', c_int, c_void_p, c_int)(config, 1)
wide = fn(cg, 'CGDisplayPixelsWide', c_size_t, c_uint32); high = fn(cg, 'CGDisplayPixelsHigh', c_size_t, c_uint32)
qe = fn(cg, 'CGDisplayUsesOpenGLAcceleration', c_int, c_uint32)
print(err, wide(d), high(d), qe(d))
