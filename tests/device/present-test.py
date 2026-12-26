#!/usr/bin/env python3
"""End-to-end test of the QEMU presentation consumer (gl-present=on) with tests/device/present-producer.c, no guest.
usage (inside nix develop): python3 tests/device/present-test.py egl-headless|none [rendernode]"""
import os, subprocess, sys, time
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "guest", "common"))
import qmp
from PIL import Image
display = sys.argv[1]
out = os.path.join(ROOT, "guest/work/present-test"); os.makedirs(out, exist_ok=True)
lib = os.path.join(out, "present-producer.so")
subprocess.run(["cc", "-O2", "-shared", "-fPIC", "-fvisibility=hidden", "-I", ROOT + "/src/device", "-o", lib,
                ROOT + "/tests/device/present-producer.c", "-lEGL", "-lGL", "-lpthread"], check=True)
def vnc_capture(path):
    """Minimal RFB 3.8 client: one full raw frame from a unix-socket VNC server (what a viewer sees)."""
    import socket, struct
    c = socket.socket(socket.AF_UNIX); c.settimeout(10); c.connect(path)
    def recv(n):
        b = b""
        while len(b) < n:
            d = c.recv(n - len(b)); assert d, "vnc closed"; b += d
        return b
    recv(12); c.sendall(b"RFB 003.008\n"); n = recv(1)[0]; recv(n); c.sendall(b"\x01"); assert recv(4) == b"\0\0\0\0"
    c.sendall(b"\x01"); w, h = struct.unpack(">HH", recv(4)); recv(16); recv(struct.unpack(">I", recv(4))[0])
    c.sendall(struct.pack(">BxxxBBBBHHHBBBxxx", 0, 32, 24, 0, 1, 255, 255, 255, 16, 8, 0))
    c.sendall(struct.pack(">BxHi", 2, 1, 0))
    time.sleep(0.5); c.sendall(struct.pack(">BBHHHH", 3, 0, 0, 0, w, h))
    im = Image.new("RGB", (w, h)); got = 0
    while got < w * h:
        kind = recv(1)[0]; assert kind == 0, kind; recv(1)
        for _ in range(struct.unpack(">H", recv(2))[0]):
            x, y, rw, rh, enc = struct.unpack(">HHHHi", recv(12)); assert enc == 0
            im.paste(Image.frombytes("RGB", (rw, rh), recv(rw * rh * 4), "raw", "BGRX"), (x, y)); got += rw * rh
    c.close()
    return im
sock = "/tmp/sbpresent.qmp"
if os.path.exists(sock): os.unlink(sock)
if display == "egl-headless":
    node = sys.argv[2] if len(sys.argv) > 2 else "/dev/dri/by-path/pci-0000:01:00.0-render"
    display = "egl-headless,rendernode=" + node
vnc = "/tmp/sbpresent.vnc"
env = dict(os.environ, SNOWBRIDGE_PRESENT_LIB=lib, SB_PRODUCER_STOP_AFTER=os.environ.get("STOP", "0"))
log = open(out + "/%s.log" % sys.argv[1], "w")
vm = subprocess.Popen([ROOT + "/.build/qemu-build/qemu-system-x86_64", "-S", "-nodefaults", "-m", "256", "-display", display,
                       "-device", "vmware-svga,passthrough-opengl-bridge=on,gl-present=on,vgamem_mb=128,gl-library="
                       + ROOT + "/.build/host/libsnowbridge-host.so", "-qmp", "unix:%s,server=on,wait=off" % sock]
                      + (["-vnc", "unix:" + vnc] if display.startswith("egl") else []),
                      env=env, stdout=log, stderr=subprocess.STDOUT)
try:
    time.sleep(3)
    q = qmp.QMP(sock, timeout=30)
    def prop(name):
        for parent in ("/machine/peripheral-anon",):
            for ch in q.cmd("qom-list", path=parent):
                try: return q.cmd("qom-get", path=parent + "/" + ch["name"], property=name)
                except Exception: pass
    for i in range(3):
        t = time.time()
        if display.startswith("egl"):
            vnc_capture(vnc).save(out + "/%s-%d.png" % (sys.argv[1], i))
        else:
            q.screendump(out + "/%s-%d.png" % (sys.argv[1], i))
        dt = time.time() - t
        im = Image.open(out + "/%s-%d.png" % (sys.argv[1], i)).convert("RGB")
        w, h = im.size
        px = [im.getpixel(p) for p in ((w // 4, h // 4), (3 * w // 4, h // 4), (w // 4, 3 * h // 4), (3 * w // 4, 3 * h // 4))]
        bar = [x for x in range(0, w, 4) if im.getpixel((x, h // 2 - 20)) == (0, 0, 0)]
        print("shot %d: %dx%d TL,TR,BL,BR=%s bar@%s in %.0f ms; frames %s dropped %s fallbacks %s" % (i, w, h, px,
              bar[:1], dt * 1000, prop("x-gl-present-frames"), prop("x-gl-present-dropped"), prop("x-gl-present-fallbacks")))
        time.sleep(1)
    q.quit()
    vm.wait(20)
finally:
    if vm.poll() is None: vm.kill()
    print("qemu rc", vm.returncode); print(open(log.name).read()[-800:])
