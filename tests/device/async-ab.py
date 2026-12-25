#!/usr/bin/env python3
"""A/B of the asynchronous stream waits on SL, quiet host only: "before" = zero-only kext (1.2.7) vs the async kext at
several gl-sync-budget-us.  Each (round, arm, resolution) is one throw-away boot: glbench (latency) and an OpenArena
timedemo (1024x640 window at 1280x800, full screen at 2560x1440).  Appends to guest/work/async-ab/results.tsv.
usage (inside nix develop): python3 tests/device/async-ab.py ROUNDS OLD_KEXT_DIR NEW_KEXT_DIR [budgets...]"""
import os, re, subprocess, sys, time
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "guest", "common"))
import qmp
rounds, old, new = int(sys.argv[1]), os.path.abspath(sys.argv[2]), os.path.abspath(sys.argv[3])
budgets = [int(x) for x in sys.argv[4:]] or [200, 2000, 4000]
out = os.path.join(ROOT, "guest/work/async-ab"); os.makedirs(out, exist_ok=True)
sock = "/tmp/sbab.qmp"; env = dict(os.environ, OS="sl", SSH_PORT="2299"); SH = ROOT + "/guest/opencl/ssh.sh"
src = open(ROOT + "/tests/guest-gl/fpsab.py").read(); exec(src[src.index("OA = ("):src.index("XON = (")])
OALOG = '"$HOME/Library/Application Support/OpenArena/baseoa/qconsole.log"'
def ssh(c, t=120):
    try: r = subprocess.run(["bash", SH, c], env=env, capture_output=True, text=True, timeout=t)
    except subprocess.TimeoutExpired: return "TIMEOUT"
    return (r.stdout + r.stderr).strip()
def pending():
    m = qmp.QMP(sock, timeout=20)
    try:
        for parent in ("/machine/peripheral-anon", "/machine/peripheral"):
            for c in m.cmd("qom-list", path=parent):
                try: return m.cmd("qom-get", path=parent + "/" + c["name"], property="x-gl-async-pending")
                except Exception: pass
    finally: m.f.close(); m.s.close()
def timedemo(full, w, h):
    ssh("rm -f %s; %s" % (OALOG, OA % (full, w, h)))
    t0 = time.time(); m = None
    while time.time() - t0 < 600 and not m:
        time.sleep(10); m = re.search(r"seconds:? ([0-9.]+) fps", ssh("grep -hE 'seconds:? [0-9.]+ fps' %s | tail -1" % OALOG))
    if not m:
        why = ssh("ps ax | grep -c '[o]penarena[.]ub'; tail -5 %s" % OALOG)[-600:]
        open(out + "/fail.log", "a").write("%s full=%d %dx%d: %s\n\n" % (time.ctime(), full, w, h, why))
    ssh("killall -9 openarena.ub; sleep 3")
    return float(m.group(1)) if m else None
arms = [("before", old, 2000)] + [("async%d" % b, new, b) for b in budgets]
for r in range(rounds):
    for res, full, w, h in (("1280x800", 0, 1024, 640), ("2560x1440", 1, 2560, 1440)):
        for name, kext, budget in arms if r % 2 == 0 else arms[::-1]:
            if os.path.exists(sock): os.unlink(sock)
            vmenv = dict(os.environ, OSNAME="sl", DISK=ROOT + "/guest/work/apps/sl.qcow2", EPHEMERAL="1", SSH_PORT="2299", QMP=sock,
                         SMP="2", RES=res, SB_ACCEL_KEXT=kext, EXTRA="-global vmware-svga.gl-sync-budget-us=%d" % budget)
            vm = subprocess.Popen(["bash", ROOT + "/guest/mac/run.sh"], env=vmenv, stdout=open(out + "/qemu.log", "w"), stderr=subprocess.STDOUT)
            try:
                time.sleep(100); ok = 0; t0 = time.time()
                while ok < 3 and time.time() - t0 < 500:
                    ok = ok + 1 if ssh("echo y", 30) == "y" else 0; time.sleep(5)
                if ok < 3: print(r, res, name, "NO SSH", flush=True); continue
                time.sleep(20)
                subprocess.run(["python3", ROOT + "/guest/mac/install-payload.py", "--os", "sl", "--port", "2299"], capture_output=True, timeout=300)
                subprocess.run(["bash", SH, "scp", ROOT + "/.build/dev/glbench", "kiloscale@127.0.0.1:/tmp/"], env=env, check=True, timeout=120)
                ssh("killall -9 openarena.ub 2>/dev/null")
                kv = ssh("kextstat | grep VMsvga2Accel | awk '{print $7}'").splitlines()[-1]
                p0 = pending(); bench = ssh("/tmp/glbench %d %d" % (w if full else 1280, h if full else 800), 600); p1 = pending()
                fps = timedemo(full, w, h); p2 = pending()
                row = [r, res, name, kv, fps, p1 - p0, p2 - p1] + [l for l in bench.splitlines() if "median" in l]
                print(*row, sep=" | ", flush=True); open(out + "/results.tsv", "a").write("\t".join(map(str, row)) + "\n")
                ssh("sudo shutdown -h now"); vm.wait(120)
            finally:
                if vm.poll() is None: vm.terminate()
