#!/usr/bin/env python3
"""Is the guest pointer where the host pointer is?  A real QEMU GTK window on a private Xvfb; xdotool moves the HOST
pointer over it (the path a user's mouse takes); the guest reports CGEventGetLocation.
usage: nix shell nixpkgs#xorg.xorgserver nixpkgs#xdotool -c nix develop -c python3 tests/device/pointer-test.py sl|lion WxH...
env: EXTRA (more qemu args), TAG"""
import json, os, socket, subprocess, sys, time
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
osn, modes, tag = sys.argv[1], sys.argv[2:], os.environ.get("TAG", "base")
out = os.path.join(ROOT, "guest/work/device/pointer"); os.makedirs(out, exist_ok=True)
try:
    socket.socket().bind(("127.0.0.1", 2299))
except OSError:
    sys.exit("port 2299 is in use: another run of mine is still up")
env = dict(os.environ, OS=osn, SSH_PORT="2299"); SH = ROOT + "/guest/opencl/ssh.sh"
def ssh(c, t=60):
    try: r = subprocess.run(["bash", SH, c], env=env, capture_output=True, text=True, timeout=t)
    except subprocess.TimeoutExpired: return "TIMEOUT"
    return (r.stdout + r.stderr).strip()
x11 = dict(os.environ, DISPLAY=":87", GDK_BACKEND="x11"); x11.pop("WAYLAND_DISPLAY", None)
xvfb = subprocess.Popen(["Xvfb", ":87", "-screen", "0", "2700x1700x24", "-nolisten", "tcp"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
time.sleep(1)
def xdo(*a):
    return subprocess.run(["xdotool", *map(str, a)], env=x11, capture_output=True, text=True).stdout.strip()
vm = None
try:
    vm = subprocess.Popen(["bash", ROOT + "/guest/mac/run.sh"], stdout=open(out + "/%s-%s.qemu.log" % (osn, tag), "w"), stderr=subprocess.STDOUT,
        env=dict(x11, OSNAME=osn, EPHEMERAL="1", SSH_PORT="2299", QMP="/tmp/sbptr.qmp", VNC="",
                 DISPLAY_OPT="gtk,zoom-to-fit=off,show-menubar=off"))
    time.sleep(100); ok = 0; t0 = time.time()
    while time.time() - t0 < 400 and ok < 3:
        ok = ok + 1 if ssh("echo y", 20) == "y" else 0; time.sleep(5)
    assert ok >= 3, "no ssh"
    time.sleep(15)
    print("tablet:", ssh("ioreg -l -w0 -r -c IOHIDEventDriver | egrep 'class IOHIDEventDriver|AbsoluteAxisBounds|ProductID|PrimaryUsage' | tr -s ' |' ' '; "
          "strings /System/Library/Extensions/IOHIDFamily.kext/Contents/MacOS/IOHIDFamily | grep -m2 AbsoluteAxis")[-700:], flush=True)
    subprocess.run(["bash", SH, "scp", ROOT + "/tests/device/setmode.py", "kiloscale@127.0.0.1:/tmp/setmode.py"], env=env, check=True, timeout=60)
    where = "python -c 'from Quartz import CGEventCreate as c, CGEventGetLocation as g; p=g(c(None)); print int(p.x), int(p.y)'"
    for mode in modes:
        w, h = map(int, mode.split("x"))
        print("mode", mode, ssh("python /tmp/setmode.py %d %d" % (w, h))[-40:], flush=True); time.sleep(10)
        wins = xdo("search", "--name", "QEMU").split()
        geo = {}
        for i in wins:
            g = dict(l.split("=") for l in xdo("getwindowgeometry", "--shell", i).split())
            if int(g["WIDTH"]) >= w: geo = g
        assert geo, "no QEMU window of the guest's size: %s" % wins
        ox, oy, gw, gh = (int(geo[k]) for k in ("X", "Y", "WIDTH", "HEIGHT"))
        print("window at %d,%d size %dx%d" % (ox, oy, gw, gh))
        ox += (gw - w) // 2; oy += (gh - h) // 2          # GTK centres the picture in a larger drawing area
        rows = []
        for fx, fy in ((0.5, 0.5), (0.1, 0.1), (0.9, 0.9), (0.9, 0.1), (0.1, 0.9), (0.25, 0.5), (0.75, 0.5), (0.02, 0.5), (0.98, 0.5), (0.5, 0.02), (0.5, 0.98)):
            tx, ty = int(w * fx), int(h * fy)
            xdo("mousemove", ox + tx - 3, oy + ty - 3); xdo("mousemove", ox + tx, oy + ty); time.sleep(0.4)
            got = ssh(where).split()[-2:]
            gx, gy = int(got[0]), int(got[1])
            rows.append((tx, ty, gx, gy))
            print("  host (%4d,%4d) -> guest (%4d,%4d)  error (%+d,%+d)" % (tx, ty, gx, gy, gx - tx, gy - ty), flush=True)
        def fit(i, size):
            pts = [(r[i] - size / 2, r[i + 2] - size / 2) for r in rows if 0 < r[i + 2] < size - 1]
            return round(sum(a * b for a, b in pts) / sum(a * a for a, b in pts), 4)
        print("stretch about the centre: x %s y %s; worst error %d px" % (fit(0, w), fit(1, h),
              max(max(abs(r[2] - r[0]), abs(r[3] - r[1])) for r in rows)), flush=True)
        json.dump(rows, open(out + "/%s-%s-%s.json" % (osn, mode, tag), "w"))
        # buttons, wheel and keys must still arrive (the keyboard has the tablet's USB ids)
        count = ("python -c 'import Quartz as Q; print \" \".join(str(Q.CGEventSourceCounterForEventType("
                 "Q.kCGEventSourceStateHIDSystemState, t)) for t in (Q.kCGEventLeftMouseDown, Q.kCGEventRightMouseDown, "
                 "Q.kCGEventScrollWheel, Q.kCGEventKeyDown))'")
        before = [int(v) for v in ssh(count).split()[-4:]]
        xdo("mousemove", ox + w // 2, oy + h // 2); xdo("click", 1); time.sleep(0.3); xdo("click", 3); time.sleep(0.5)
        xdo("key", "Escape"); xdo("click", 4); xdo("click", 5); time.sleep(0.3); xdo("key", "shift"); xdo("key", "a"); time.sleep(1)
        after = [int(v) for v in ssh(count).split()[-4:]]
        print("events delivered (left, right, wheel, keydown):", [b - a for a, b in zip(before, after)], flush=True)
    ssh("sudo -n shutdown -h now"); vm.wait(90)
finally:
    if vm and vm.poll() is None:
        vm.terminate()
    xvfb.terminate()
