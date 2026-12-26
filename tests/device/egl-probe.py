#!/usr/bin/env python3
"""Which EGL does each display connection of this session get, and can it import NVIDIA's block-linear dma-bufs?
No window or surface is created.  usage (inside nix develop): python3 tests/device/egl-probe.py"""
import ctypes as c, ctypes.util, os, sys
NV_MOD = 0x300000000e08014
egl = c.CDLL("libEGL.so.1")
egl.eglGetProcAddress.restype = c.c_void_p
egl.eglGetProcAddress.argtypes = [c.c_char_p]
egl.eglQueryString.restype = c.c_char_p
egl.eglQueryString.argtypes = [c.c_void_p, c.c_int]
egl.eglInitialize.argtypes = [c.c_void_p, c.c_void_p, c.c_void_p]
def proc(name, *types):
    p = egl.eglGetProcAddress(name.encode())
    return c.CFUNCTYPE(*types)(p) if p else None
get_platform = proc("eglGetPlatformDisplayEXT", c.c_void_p, c.c_uint, c.c_void_p, c.c_void_p)
def report(label, platform, native):
    d = get_platform(platform, native, None)
    if not d or not egl.eglInitialize(d, None, None):
        print(label, ": eglInitialize failed"); return
    ext = egl.eglQueryString(d, 0x3055).decode()
    line = "%s: vendor=%s dma_buf_import=%s modifiers=%s" % (label, egl.eglQueryString(d, 0x3053).decode(),
        "EGL_EXT_image_dma_buf_import " in ext + " ", "EGL_EXT_image_dma_buf_import_modifiers" in ext)
    q = proc("eglQueryDmaBufModifiersEXT", c.c_uint, c.c_void_p, c.c_int, c.c_int, c.c_void_p, c.c_void_p, c.c_void_p)
    if q and "import_modifiers" in ext:
        for name, fourcc in (("XR24", 0x34325258), ("AR24", 0x34325241), ("AB24", 0x34324241)):
            mods = (c.c_uint64 * 256)(); ext_only = (c.c_uint * 256)(); n = c.c_int()
            q(d, fourcc, 256, mods, ext_only, c.byref(n))
            listed = [mods[i] for i in range(n.value)]
            line += " %s:nvmod=%s%s(%d)" % (name, NV_MOD in listed,
                    " ext-only" if NV_MOD in listed and ext_only[listed.index(NV_MOD)] else "", n.value)
    print(line)
if os.environ.get("WAYLAND_DISPLAY"):
    wl = c.CDLL("libwayland-client.so.0"); wl.wl_display_connect.restype = c.c_void_p; wl.wl_display_connect.argtypes = [c.c_char_p]
    w = wl.wl_display_connect(None)
    if w: report("wayland %s" % os.environ["WAYLAND_DISPLAY"], 0x31D8, w)
    else: print("wayland: cannot connect")
if os.environ.get("DISPLAY"):
    x = c.CDLL("libX11.so.6"); x.XOpenDisplay.restype = c.c_void_p; x.XOpenDisplay.argtypes = [c.c_char_p]
    xd = x.XOpenDisplay(None)
    if xd: report("x11 %s" % os.environ["DISPLAY"], 0x31D5, xd)
    else: print("x11: cannot connect")
devices = (c.c_void_p * 8)(); n = c.c_int()
proc("eglQueryDevicesEXT", c.c_uint, c.c_int, c.c_void_p, c.c_void_p)(8, devices, c.byref(n))
for i in range(n.value):
    report("device %d" % i, 0x313F, devices[i])
