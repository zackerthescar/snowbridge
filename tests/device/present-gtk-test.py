#!/usr/bin/env python3
"""QEMU -display gtk,gl=on with the stand-alone producer inside a private headless weston (nothing on the desktop).
usage: nix shell nixpkgs#weston -c python3 tests/device/present-gtk-test.py   (after present-test.py built the producer)"""
import glob, os, shutil, subprocess, sys, time
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "guest", "common"))
import qmp
out = os.path.join(ROOT, "guest/work/present-test"); os.makedirs(out + "/gtk", exist_ok=True)
for f in glob.glob(out + "/gtk/*.png"): os.remove(f)
env = dict(os.environ, WAYLAND_DISPLAY="sb-present-wl")
for k in ("DISPLAY", "XAUTHORITY"): env.pop(k, None)
w = subprocess.Popen(["weston", "--backend=headless", "--renderer=gl", "--socket=sb-present-wl", "--width=1600",
                      "--height=1000", "--idle-time=0", "--debug"], env=env, stdout=open(out + "/weston.log", "w"), stderr=subprocess.STDOUT)
sock = "/tmp/sbgtk.qmp"
if os.path.exists(sock): os.unlink(sock)
vm = None
try:
    time.sleep(3)
    vm = subprocess.Popen([ROOT + "/.build/qemu-build/qemu-system-x86_64", "-S", "-nodefaults", "-m", "256",
        "-display", "gtk,gl=on,zoom-to-fit=off", "-device", "vmware-svga,passthrough-opengl-bridge=on,gl-present=on,vgamem_mb=128,"
        "gl-library=" + ROOT + "/.build/host/libsnowbridge-host.so", "-qmp", "unix:%s,server=on,wait=off" % sock],
        env=dict(env, SNOWBRIDGE_PRESENT_LIB=out + "/present-producer.so", GDK_BACKEND="wayland"),
        stdout=open(out + "/gtk.log", "w"), stderr=subprocess.STDOUT)
    time.sleep(5)
    q = qmp.QMP(sock, timeout=30)
    def prop(name):
        for ch in q.cmd("qom-list", path="/machine/peripheral-anon"):
            try: return q.cmd("qom-get", path="/machine/peripheral-anon/" + ch["name"], property=name)
            except Exception: pass
    a = prop("x-gl-present-frames"); time.sleep(5); b = prop("x-gl-present-frames")
    print("frames/s %.1f dropped %s fallbacks %s" % ((b - a) / 5.0, prop("x-gl-present-dropped"), prop("x-gl-present-fallbacks")))
    subprocess.run(["weston-screenshooter"], env=env, cwd=out + "/gtk", timeout=20)
    print("screenshot:", glob.glob(out + "/gtk/*.png"))
    q.quit(); vm.wait(20); print("qemu rc", vm.returncode)
finally:
    if vm and vm.poll() is None: vm.kill()
    w.terminate(); w.wait(10)
    print(open(out + "/gtk.log").read()[-600:])
    print("\n".join(l for l in open(out + "/weston.log").read().splitlines() if "EGL vendor" in l or "GL renderer" in l))
