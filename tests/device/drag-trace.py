#!/usr/bin/env python3
"""Trace a Finder window drag: publications, executor op times, guest stacks.  QEMU gtk in a private headless weston.
usage: nix shell nixpkgs#weston -c nix develop -c python3 tests/device/drag-trace.py sl|lion [label] [RES]
env passes through to QEMU (e.g. SNOWBRIDGE_GL_ALIAS=1)."""
import json, math, os, subprocess, sys, time
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "guest", "common"))
sys.path.insert(0, os.path.join(ROOT, "tests", "guest-gl"))
import qmp, present
osn = sys.argv[1]; label = sys.argv[2] if len(sys.argv) > 2 else "base"; res = sys.argv[3] if len(sys.argv) > 3 else "2560x1440"
W, H = map(int, res.split("x"))
out = os.path.join(ROOT, "guest/work/drag/%s-%s-%s" % (osn, res, label)); os.makedirs(out, exist_ok=True)
sock = "/tmp/sbdrag.qmp"; env = dict(os.environ, OS=osn, SSH_PORT="2299"); SH = ROOT + "/guest/opencl/ssh.sh"
probe = out + "/probe.log"
for f in (probe, out + "/qemu.log", sock):
    if os.path.exists(f): os.unlink(f)
def ssh(c, t=120):
    try: r = subprocess.run(["bash", SH, c], env=env, capture_output=True, text=True, timeout=t)
    except subprocess.TimeoutExpired: return "TIMEOUT"
    return (r.stdout + r.stderr).strip()
wl = dict(os.environ, WAYLAND_DISPLAY="sb-drag-wl"); wl.pop("DISPLAY", None)
weston = subprocess.Popen(["weston", "--backend=headless", "--renderer=gl", "--socket=sb-drag-wl", "--width=2700", "--height=1600",
                           "--idle-time=0"], env=wl, stdout=open(out + "/weston.log", "w"), stderr=subprocess.STDOUT)
time.sleep(3)
vm = subprocess.Popen(["bash", ROOT + "/guest/mac/run.sh"], stdout=open(out + "/qemu.log", "w"), stderr=subprocess.STDOUT,
    env=dict(wl, OSNAME=osn, EPHEMERAL="1", SSH_PORT="2299", QMP=sock, RES=res, DISPLAY_OPT="gtk,zoom-to-fit=off", VNC="",
             GDK_BACKEND="wayland", SNOWBRIDGE_GL_TRACE="1", SNOWBRIDGE_PRESENT_PROBE=probe))
try:
    t0 = time.time(); ok = 0; time.sleep(100)
    while time.time() - t0 < 400 and ok < 3:
        ok = ok + 1 if ssh("echo y", 20) == "y" else 0; time.sleep(5)
    if ok < 3: sys.exit("no ssh")
    time.sleep(20)
    ssh("osascript -e 'tell application \"Finder\" to activate' -e 'tell application \"Finder\" to open (path to applications folder)' "
        "-e 'tell application \"Finder\" to set bounds of front window to {100, 100, 740, 500}'")
    time.sleep(8)
    q = qmp.QMP(sock, timeout=30); q.cal = (1, 0, 1, 0)
    move = lambda x, y: q.move(x, y, w=W, h=H)
    button = lambda down: q.cmd("input-send-event", events=[{"type": "btn", "data": {"down": down, "button": "left"}}])
    mark_log = os.path.getsize(out + "/qemu.log")
    move(420, 88); time.sleep(0.2); button(True)
    ssh("cat > /tmp/s.sh <<'E'\nsudo -n sample WindowServer 6 1 -file /tmp/ws.txt >/dev/null 2>&1 &\nsample Finder 6 1 -file /tmp/finder.txt >/dev/null 2>&1 &\n"
        "sleep 3; ps axo pcpu,comm -r | head -8 >/tmp/cpu.txt; wait\nE\nnohup sh /tmp/s.sh >/dev/null 2>&1 &")
    at = os.path.getsize(probe) if os.path.exists(probe) else 0
    ta = time.monotonic_ns(); n = 0; s = time.time()
    while time.time() - s < 12:
        n += 1; a = n / 60 * math.pi
        move(420 + 150 * math.sin(a), 88 + 100 * (1 - math.cos(a)))
        time.sleep(max(0, s + n / 60 - time.time()))
    tb = time.monotonic_ns(); button(False)
    q.screendump(out + "/end.png")
    time.sleep(8)
    lines = open(probe).read()[at:].split("\n")
    r = present.analyse_changes(present.parse(lines), ta, tb)
    r["pointer_moves_per_s"] = round(n / 12, 1)
    rects = [(int(f[3]), int(f[4])) for f in (l.split() for l in lines) if len(f) == 8 and ta <= int(f[0]) <= tb]
    r["publications"] = len(rects); r["mean_rect_mpix"] = round(sum(w * h for w, h in rects) / max(1, len(rects)) / 1e6, 2)
    print(json.dumps(r), flush=True)
    print(ssh("cat /tmp/cpu.txt"))
    for f in ("ws.txt", "finder.txt"):
        open(out + "/" + f, "w").write(ssh("sudo -n cat /tmp/" + f))
    open(out + "/drag-qemu.log", "w").write(open(out + "/qemu.log", errors="replace").read()[mark_log:])
    q.f.close(); q.s.close()
    ssh("sudo -n shutdown -h now"); vm.wait(90)
finally:
    if vm.poll() is None:
        try: m = qmp.QMP(sock, timeout=10); m.quit()
        except Exception: vm.terminate()
    weston.terminate()
