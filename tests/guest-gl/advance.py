#!/usr/bin/env python3
"""advance.py OS LIB TRIALS TAG [ENV=V ...] : does the screen keep advancing with Chess open?  One boot of the app VM (vm.sh, frozen QEMU
guest/work/apps/snap/qemu) with LIB; each trial opens Chess, waits, screendumps twice >60 s apart and requires: Chess process alive, the
menu-bar clock region changed, and the menu bar present.  Prints one line per trial and a summary; screenshots in guest/work/apps/advance/TAG."""
import os, shutil, subprocess, sys, time
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
W = os.environ.get("APPS_DIR") or os.path.join(ROOT, "guest", "work", "apps")
SNAP = os.environ.get("SNAP") or os.path.join(W, "snap")
sys.path.insert(0, os.path.join(ROOT, "guest", "common"))
from qmp import QMP
osn, lib, trials, tag = sys.argv[1], sys.argv[2], int(sys.argv[3]), sys.argv[4]
env = dict(os.environ, OS=osn, **dict(a.split("=", 1) for a in sys.argv[5:]))
out = os.path.join(W, "advance", tag); os.makedirs(out, exist_ok=True)
shutil.copyfile(lib, os.path.join(SNAP, "libsnowbridge-host.so"))
def ssh(cmd, t=30, tries=8):
    for _ in range(tries):
        try:
            r = subprocess.run([os.path.join(ROOT, "tests/guest-gl/vm.sh"), "ssh", cmd + "; echo __OK__"], env=env, capture_output=True, timeout=t)
            s = r.stdout.decode(errors="replace")
            if "__OK__" in s: return s.replace("__OK__", "").strip()
        except subprocess.TimeoutExpired: pass
        time.sleep(6)
    return None
def shot(name):
    p = os.path.join(out, name + ".ppm")
    q = QMP(os.path.join(W, osn + ".qmp")); q.cmd("screendump", filename=p); q.f.close(); q.s.close()
    time.sleep(0.5)
    with open(p, "rb") as f:
        assert f.readline().strip() == b"P6"
        w, h = map(int, f.readline().split()); f.readline(); data = f.read()
    return w, h, data
def region(img, x0, y0, x1, y1):
    w, _, d = img
    return b"".join(d[(y * w + x0) * 3:(y * w + x1) * 3] for y in range(y0, y1))
def mean(img, *r):
    b = region(img, *r); n = len(b) // 3
    return [sum(b[c::3]) // n for c in range(3)]
vm = subprocess.Popen([os.path.join(ROOT, "tests/guest-gl/vm.sh"), "run"], env=env, stdout=open(os.path.join(out, "qemu.log"), "w"), stderr=subprocess.STDOUT)
ok = 0
try:
    t0 = time.time()
    while time.time() - t0 < 300:
        time.sleep(8)
        if vm.poll() is not None: print(tag, "VM exited during boot"); sys.exit(1)
        s = ssh("ps ax | grep -c '[F]inder.app'", 15, 1)
        if s and s.isdigit() and s != "0": break
    time.sleep(50)
    boot = shot("boot"); print(tag, "boot menubar", mean(boot, 300, 2, 900, 18), flush=True)
    for k in range(trials):
        ssh("open -a Chess"); time.sleep(15)
        alive = ssh("ps ax -o comm | grep -c 'MacOS/[C]hess'")
        a = shot("t%02da" % k); time.sleep(64); b = shot("t%02db" % k)
        w = a[0]; clock = (w - 140, 2, w - 40, 18)
        adv = region(a, *clock) != region(b, *clock); bar = mean(b, 300, 2, 900, 18); barok = sum(bar) > 450
        good = alive == "1" and adv and barok and vm.poll() is None
        ok += good
        print(tag, "trial %d: chess=%s clock-advanced=%s menubar=%s %s" % (k, alive, adv, bar, "OK" if good else "FAIL"), flush=True)
        if good: os.unlink(os.path.join(out, "t%02da.ppm" % k)); os.unlink(os.path.join(out, "t%02db.ppm" % k))
        ssh("killall Chess; true"); time.sleep(6)
        if vm.poll() is not None: break
finally:
    stalls = sum(l.startswith("STALL name") for l in open(os.path.join(out, "qemu.log"), errors="replace"))
    print(tag, "SUMMARY %d/%d advancing, stall dumps %d" % (ok, trials, stalls), flush=True)
    # stop only the VM this script started: QMP quit, then our own child process (never pkill by pattern: other users' VMs run here)
    try:
        q = QMP(os.path.join(W, osn + ".qmp")); q.cmd("quit"); q.f.close(); q.s.close()
    except Exception as e:
        print(tag, "QMP quit failed:", e, flush=True)
    try: vm.wait(timeout=60)
    except subprocess.TimeoutExpired: vm.kill(); vm.wait()
