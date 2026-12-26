#!/usr/bin/env python3
"""Finder window drag vs resolution: one boot per size, RUNS drags of SECONDS each (same circle in guest pixels).
usage (inside nix shell nixpkgs#weston + nix develop, QUIET host): python3 tests/device/drag-sweep.py sl|lion TAG WxH...
(boot sizes).  DRAG_MODES="WxH,WxH": within each boot switch the guest display to these modes and drag in each.
env: DRAG_RATE (pointer moves/s, 60), DRAG_PREP (guest shell command; the guest is rebooted after it), RUNS (3), SECONDS (20)"""
import socket, json, math, os, subprocess, sys, time
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "guest", "common")); sys.path.insert(0, os.path.join(ROOT, "tests", "guest-gl"))
import qmp, present
osn, tag, sizes = sys.argv[1], sys.argv[2], sys.argv[3:]
RATE = int(os.environ.get("DRAG_RATE", "60")); RUNS = int(os.environ.get("RUNS", "3")); SECS = int(os.environ.get("SECONDS", "20"))
base = os.path.join(ROOT, "guest/work/drag/sweep-%s-%s" % (osn, tag)); os.makedirs(base, exist_ok=True)
sock = "/tmp/sbsweep.qmp"; env = dict(os.environ, OS=osn, SSH_PORT="2299"); SH = ROOT + "/guest/opencl/ssh.sh"
try:    # two harness runs on one port/socket talk to each other's guest: refuse
    socket.socket().bind(("127.0.0.1", 2299))
except OSError:
    sys.exit("port 2299 is in use: another run of mine is still up")
def ssh(c, t=90):
    try: r = subprocess.run(["bash", SH, c], env=env, capture_output=True, text=True, timeout=t)
    except subprocess.TimeoutExpired: return "TIMEOUT"
    return (r.stdout + r.stderr).strip()
def pending(m):
    """x-gl-async-pending via the already open QMP connection (QEMU serves one client at a time)"""
    for ch in m.cmd("qom-list", path="/machine/peripheral-anon"):
        try: return m.cmd("qom-get", path="/machine/peripheral-anon/" + ch["name"], property="x-gl-async-pending")
        except RuntimeError: pass
def wait_ssh(first):
    time.sleep(first); ok = 0; t0 = time.time()
    while time.time() - t0 < 400 and ok < 3:
        ok = ok + 1 if ssh("echo y", 20) == "y" else 0; time.sleep(5)
    return ok >= 3
wl = dict(os.environ, WAYLAND_DISPLAY="sb-sweep-wl"); wl.pop("DISPLAY", None)
weston = subprocess.Popen(["weston", "--backend=headless", "--renderer=gl", "--socket=sb-sweep-wl", "--width=2700",
                           "--height=1600", "--idle-time=0"], env=wl, stdout=open(base + "/weston.log", "w"), stderr=subprocess.STDOUT)
time.sleep(3)
try:
    for res in sizes:
        probe, ui = base + "/%s.probe" % res, base + "/%s.ui" % res
        for f in (probe, ui, sock):
            if os.path.exists(f): os.unlink(f)
        vm = subprocess.Popen(["bash", ROOT + "/guest/mac/run.sh"], stdout=open(base + "/%s.qemu.log" % res, "w"), stderr=subprocess.STDOUT,
            env=dict(wl, OSNAME=osn, EPHEMERAL="1", SSH_PORT="2299", QMP=sock, RES=res, DISPLAY_OPT="gtk,zoom-to-fit=off", VNC="",
                     GDK_BACKEND="wayland", SNOWBRIDGE_PRESENT_PROBE=probe, SNOWBRIDGE_UI_TRACE=ui))
        try:
            if not wait_ssh(100): print(res, "NO SSH", flush=True); continue
            if os.environ.get("DRAG_PREP"):
                print("prep:", ssh(os.environ["DRAG_PREP"])[-200:]); ssh("sudo -n shutdown -r now"); time.sleep(30)
                if not wait_ssh(60): print(res, "NO SSH after prep", flush=True); continue
            time.sleep(20)
            ssh("osascript -e 'tell application \"Finder\" to activate' -e 'tell application \"Finder\" to open (path to applications folder)' "
                "-e 'tell application \"Finder\" to set bounds of front window to {100, 100, 740, 500}'")
            time.sleep(8)
            q = qmp.QMP(sock, timeout=30)
            for mode in (os.environ.get("DRAG_MODES", "").split(",") if os.environ.get("DRAG_MODES") else [""]):
              if mode:
                mw, mh = mode.split("x")
                subprocess.run(["bash", SH, "scp", ROOT + "/tests/device/setmode.py", "kiloscale@127.0.0.1:/tmp/setmode.py"], env=env, check=True, timeout=60)
                sw = "python /tmp/setmode.py %s %s" % (mw, mh)
                print("mode", mode, "-> (err, w, h, QE):", ssh(sw)[-60:], flush=True); time.sleep(8)
                ssh("osascript -e 'tell application \"Finder\" to set bounds of front window to {100, 100, 740, 500}'"); time.sleep(3)
              q.screendump(base + "/%s.png" % res)
              with open(base + "/%s.png" % res, "rb") as f:
                  head = f.read(24); W, H = int.from_bytes(head[16:20], "big"), int.from_bytes(head[20:24], "big")
              if mode and "%dx%d" % (W, H) != mode:
                  print("MODE NOT APPLIED: screen is %dx%d, wanted %s" % (W, H, mode), flush=True); continue
              move = lambda x, y: q.move(x, y, w=W, h=H)
              button = lambda down: q.cmd("input-send-event", events=[{"type": "btn", "data": {"down": down, "button": "left"}}])
              subprocess.run(["bash", SH, "scp", ROOT + "/tests/device/winwatch.py", "kiloscale@127.0.0.1:/tmp/winwatch.py"], env=env, check=True, timeout=60)
              for run in range(RUNS):
                  ssh("osascript -e 'tell application \"Finder\" to activate' -e 'tell application \"Finder\" to set bounds of front window to {100, 100, 740, 500}'")
                  time.sleep(1.5); move(420, 88); time.sleep(0.5); button(True)
                  watch = subprocess.Popen(["bash", SH, "python /tmp/winwatch.py %d" % (SECS + 4)], env=env, stdout=subprocess.PIPE, text=True)
                  time.sleep(1); p0 = pending(q); at = os.path.getsize(probe); ta = time.monotonic_ns(); n = 0; s = time.time()
                  while time.time() - s < SECS:
                      n += 1; a = n / RATE * math.pi
                      move(420 + 150 * math.sin(a), 88 + 100 * (1 - math.cos(a)))
                      time.sleep(max(0, s + n / RATE - time.time()))
                  tb = time.monotonic_ns(); button(False); time.sleep(1)
                  p1 = pending(q); lines = open(probe).read()[at:].split("\n")
                  r = present.analyse_changes(present.parse(lines), ta, tb)
                  w_ = watch.communicate(timeout=90)[0].strip().splitlines()[-1].split()
                  row = {"window_moves_per_s": round(float(w_[0]) * (SECS + 4) / SECS, 1), "res": res, "mode": mode, "actual": "%dx%d" % (W, H), "mpix": round(W * H / 1e6, 2), "run": run, "rate": RATE,
                         "changes_per_s": r.get("displayed_changes_per_s"), "updates_per_s": r.get("updates_per_s"),
                         "pending_per_update": round((p1 - p0) / max(1, (r.get("updates_per_s") or 0) * SECS), 2), "pending": p1 - p0, "ms_per_change": round(1000 / r["displayed_changes_per_s"], 1) if r.get("displayed_changes_per_s") else None}
                  if row["window_moves_per_s"] < 10: row["INVALID"] = "the window did not move"
                  print(json.dumps(row), flush=True); open(base + "/results.jsonl", "a").write(json.dumps(row) + "\n")
                  time.sleep(3)
            q.f.close(); q.s.close()
            ssh("sudo -n shutdown -h now"); vm.wait(90)
        finally:
            if vm.poll() is None:
                try: m = qmp.QMP(sock, timeout=10); m.quit(); vm.wait(30)
                except Exception: vm.terminate()
finally:
    weston.terminate()
