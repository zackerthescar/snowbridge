#!/usr/bin/env python3
"""menubar.py [boots-per-arm] : does Lion's menu bar appear after login?  Arms, alternating:
  nossh  VIM device, nothing talks to the guest        ssh  same + ssh polled every 8 s from power-on (advance.py's way)
  vim0   stock VGA without VIM's kexts, ssh polled
Run inside `nix develop`, with APPS_DIR / SNAP / SSH_PORT naming your private directory (vm.sh).  Each boot is a throwaway
overlay of guest/work/apps/lion.qcow2; the screen is sampled 60, 80 and 100 s after power-on by QMP screendump.  Waits
while two QEMUs are already running on the host.  Stops only the VM it started."""
import os, shutil, subprocess, sys, time
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
W = os.environ["APPS_DIR"]
VM = os.path.join(ROOT, "tests", "guest-gl", "vm.sh")
sys.path.insert(0, os.path.join(ROOT, "guest", "common"))
from qmp import QMP
OUT = os.path.join(W, "menubar")
DISK = os.path.join(W, "throwaway-lion.qcow2")

def qemus():
    n = 0
    for p in os.listdir("/proc"):
        if p.isdigit():
            try:
                exe = os.path.basename(os.readlink("/proc/%s/exe" % p))
            except OSError:
                continue
            n += exe.startswith("qemu") and "system" in exe or exe in ("qemu", "qemu.real")
    return n

def boot(arm, k):
    while qemus() >= 2:
        time.sleep(20)
    if os.path.exists(DISK):
        os.remove(DISK)
    subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-b", os.path.join(ROOT, "guest/work/apps/lion.qcow2"), "-F", "qcow2", DISK], check=True)
    env = dict(os.environ, OS="lion", DISK=DISK, VIM="0" if arm == "vim0" else "1")
    vm = subprocess.Popen([VM, "run"], env=env, stdout=open(os.path.join(OUT, "%s%d.log" % (arm, k)), "w"), stderr=subprocess.STDOUT)
    t0, res, ssh_ok = time.time(), [], 0
    try:
        for when in (60, 80, 100):
            while time.time() - t0 < when:
                if arm != "nossh":
                    try:
                        r = subprocess.run([VM, "ssh", "true"], env=env, capture_output=True, timeout=8)
                        ssh_ok += r.returncode == 0
                    except subprocess.TimeoutExpired:
                        pass
                    time.sleep(min(8, max(0, t0 + when - time.time())))
                else:
                    time.sleep(t0 + when - time.time() if t0 + when > time.time() else 0)
            path = os.path.join(OUT, "%s%d-%d.ppm" % (arm, k, when))
            q = QMP(os.path.join(W, "lion.qmp")); q.cmd("screendump", filename=path); q.f.close(); q.s.close()
            d = open(path, "rb").read().split(b"\n", 3)
            w, h = map(int, d[1].split())
            px = d[3]
            mean = sum(sum(px[y * w * 3:(y + 1) * w * 3]) for y in range(2, 20)) // (18 * w * 3)
            dock = len({px[(y * w + x) * 3:(y * w + x) * 3 + 3] for y in range(h - 70, h - 10, 3) for x in range(w // 4, 3 * w // 4, 7)})
            res.append("t=%d %dx%d strip=%d %s colours_at_dock=%d" % (when, w, h, mean, "BAR" if mean > 150 else "no-bar", dock))
        print(arm, k, "ssh_ok=%d" % ssh_ok, " | ".join(res), flush=True)
    finally:
        try:
            q = QMP(os.path.join(W, "lion.qmp")); q.cmd("quit")
        except Exception:
            vm.terminate()
        vm.wait(timeout=60)

os.makedirs(OUT, exist_ok=True)
for k in range(int(sys.argv[1]) if len(sys.argv) > 1 else 3):
    for arm in ("nossh", "ssh", "vim0"):
        if "%s%d" % (arm, k) not in os.environ.get("SKIP", "").split(","):     # resume an interrupted series
            boot(arm, k)
os.remove(DISK)
print("DONE", flush=True)
