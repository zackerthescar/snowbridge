#!/usr/bin/env python3
"""One short, normal QEMU window on the REAL desktop session showing the stand-alone producer (no guest).  Rules (lead /
user): titled "SnowBridge test", self-closing even if this script dies (timeout -k), no fullscreen/grab/input, 60 Hz tiny
frames, stops at the first new kernel Xid.  usage (nix develop): python3 tests/device/desktop-window-test.py wayland|x11 [seconds] [GDK_SCALE]"""
import os, re, subprocess, sys, time
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "guest", "common"))
import qmp
backend = sys.argv[1]; seconds = min(int(sys.argv[2]) if len(sys.argv) > 2 else 45, 100)
scale = sys.argv[3] if len(sys.argv) > 3 else ""
tag = backend + ("-scale" + scale if scale else "")
out = os.path.join(ROOT, "guest/work/present-test/desktop"); os.makedirs(out, exist_ok=True)
def xids():
    return subprocess.run(["journalctl", "-k", "--no-pager", "-g", "Xid"], capture_output=True, text=True).stdout.count("NVRM: Xid")
env = dict(os.environ)
for l in subprocess.run(["systemctl", "--user", "show-environment"], capture_output=True, text=True).stdout.splitlines():
    k, _, v = l.partition("=")
    if k in ("WAYLAND_DISPLAY", "DISPLAY", "XAUTHORITY", "XDG_CURRENT_DESKTOP", "XDG_SESSION_TYPE", "DBUS_SESSION_BUS_ADDRESS"):
        env[k] = v
env.update(GDK_BACKEND=backend, SNOWBRIDGE_PRESENT_LIB=ROOT + "/guest/work/present-test/present-producer.so",
           SB_PRODUCER_RESIZE_AT=str(seconds * 30))
if scale: env["GDK_SCALE"] = scale
if backend == "wayland": env["WAYLAND_DEBUG"] = "client"
sock = "/tmp/sbdesk.qmp"
if os.path.exists(sock): os.unlink(sock)
before = xids(); print("Xid before:", before)
log = open(out + "/%s.log" % tag, "w")
vm = subprocess.Popen(["timeout", "-k", "5", str(seconds + 8), ROOT + "/.build/qemu-build/qemu-system-x86_64", "-S", "-nodefaults",
    "-m", "128", "-name", "SnowBridge test", "-display", "gtk,gl=on,zoom-to-fit=off,show-menubar=off,grab-on-hover=off",
    "-device", "vmware-svga,passthrough-opengl-bridge=on,gl-present=on,vgamem_mb=64,gl-library=" + ROOT +
    "/.build/host/libsnowbridge-host.so", "-qmp", "unix:%s,server=on,wait=off" % sock], env=env, stdout=log, stderr=subprocess.STDOUT)
try:
    time.sleep(4)
    q = qmp.QMP(sock, timeout=10)
    def prop(name):
        for ch in q.cmd("qom-list", path="/machine/peripheral-anon"):
            try: return q.cmd("qom-get", path="/machine/peripheral-anon/" + ch["name"], property=name)
            except Exception: pass
    t0 = time.time(); a = prop("x-gl-present-frames"); d0 = prop("x-gl-present-dropped"); shot = False
    while time.time() - t0 < seconds - 8 and vm.poll() is None:
        time.sleep(1)
        if xids() != before:
            print("NEW Xid - stopping"); break
        if backend == "x11" and not shot and time.time() - t0 > 3:
            shot = True     # our own window's pixels only, via XGetImage on its id
            r = subprocess.run(["nix", "shell", "nixpkgs#xorg.xwd", "nixpkgs#imagemagick", "-c", "bash", "-c",
                'xwd -silent -name "QEMU (SnowBridge test) [Paused]" | magick xwd:- ' + out + "/x11-window.png"], env=env,
                capture_output=True, text=True, timeout=60)
            print("own-window capture:", r.returncode, r.stderr.strip()[:200])
    b = prop("x-gl-present-frames"); dt = time.time() - t0
    print("consumer: %.1f frames/s over %.0f s, dropped %s, fallbacks %s" % ((b - a) / dt, dt, prop("x-gl-present-dropped") - d0,
          prop("x-gl-present-fallbacks")))
    q.quit(); vm.wait(15)
finally:
    if vm.poll() is None: vm.kill(); vm.wait(10)
    print("qemu rc", vm.returncode, "Xid after:", xids())
log.close()
text = open(out + "/%s.log" % tag, errors="replace").read()
print("\n".join(l for l in text.splitlines() if re.search("present-producer|warn|gl-present|cannot|error", l, re.I) and "wl_" not in l)[:900])
if backend == "wayland":
    # frame callbacks the compositor sent for our surface(s): the pacing the compositor allowed, not photons
    done = [float(m.group(1)) for m in re.finditer(r"\[\s*([0-9.]+)\]\s+(?:\{[^}]*\}\s*)?wl_callback[#@]\d+\.done", text)]
    commits = len(re.findall(r"-> wl_surface[#@]\d+\.commit", text))
    gaps = sorted(b - a for a, b in zip(done, done[1:]) if 0 < b - a < 1000)
    if gaps:
        print("wayland: %d commits, %d frame callbacks, interval ms p50 %.1f p90 %.1f p99 %.1f" % (commits, len(done),
              gaps[len(gaps) // 2], gaps[int(len(gaps) * .9)], gaps[int(len(gaps) * .99)]))
    else:
        print("wayland: %d commits, no frame callbacks parsed; sample:" % commits,
              [l for l in text.splitlines() if "wl_" in l][:5])
