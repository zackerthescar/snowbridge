#!/usr/bin/env python3
"""Long GPU operations on SMP=2 with the async-wait kext (throw-away disk writes): tests/guest-gl/longwork with a second
thread unmapping, `kill -9` during a 20 s kernel, panic reports, and the device's x-gl-async-pending counter.
usage (inside nix develop): python3 tests/device/async-test.py sl|lion [kext: dir|vim|default] [budget-us]"""
import os, subprocess, sys, time
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "guest", "common"))
import qmp
osn = sys.argv[1]; kext = sys.argv[2] if len(sys.argv) > 2 else os.path.join(ROOT, "guest/work/kext")
out = os.path.join(ROOT, "guest/work/async-test"); os.makedirs(out, exist_ok=True)
sock = "/tmp/sbasync.qmp"; env = dict(os.environ, OS=osn, SSH_PORT="2299"); SH = ROOT + "/guest/opencl/ssh.sh"
def ssh(c, t=200):
    try: r = subprocess.run(["bash", SH, c], env=env, capture_output=True, text=True, timeout=t)
    except subprocess.TimeoutExpired: return "TIMEOUT"
    return (r.stdout + r.stderr).strip()
def q(fn):
    m = qmp.QMP(sock, timeout=20)
    try: return fn(m)
    finally: m.f.close(); m.s.close()
def pending():
    def f(m):
        for parent in ("/machine/peripheral-anon", "/machine/peripheral"):
            for c in m.cmd("qom-list", path=parent):
                try: return m.cmd("qom-get", path=parent + "/" + c["name"], property="x-gl-async-pending")
                except Exception: pass
    return q(f)
if os.path.exists(sock): os.unlink(sock)
vmenv = dict(os.environ, OSNAME=osn, EPHEMERAL="1", SSH_PORT="2299", QMP=sock, SMP="2")
if kext != "default": vmenv["SB_ACCEL_KEXT"] = kext
vm = subprocess.Popen(["bash", ROOT + "/guest/mac/run.sh"], env=vmenv, stdout=open(out + "/%s-qemu.log" % osn, "w"), stderr=subprocess.STDOUT)
try:
    time.sleep(100); ok = 0; t0 = time.time()
    while ok < 3 and time.time() - t0 < 500:
        ok = ok + 1 if ssh("echo y", 30) == "y" else 0; time.sleep(5)
    if ok < 3:
        q(lambda m: m.screendump(out + "/%s-nossh.png" % osn)); sys.exit("no ssh")
    print("kext:", [l for l in ssh("sysctl -n hw.ncpu; kextstat | grep VMsvga2Accel | awk '{print $6,$7}'").splitlines()], flush=True)
    subprocess.run(["bash", SH, "scp", ROOT + "/guest/work/apps/bin/longwork", ROOT + "/.build/dev/glprobe", "kiloscale@127.0.0.1:/tmp/"], env=env, check=True, timeout=120)
    print("glprobe:", [l for l in ssh("/tmp/glprobe").splitlines() if "pixel" in l], flush=True)
    def alive(tag):
        if ssh("echo y", 40) != "y":
            q(lambda m: m.screendump(out + "/%s-%s-dead.png" % (osn, tag))); print("GUEST DEAD after", tag); raise SystemExit(1)
    for api, mode, secs in [("cl", "finish", 0.5), ("cl", "finish", 1), ("cl", "events", 2), ("gl", "finish", 1), ("gl", "readpixels", 1),
                            ("cl", "finish", 5), ("cl", "finish", 20)]:
        p0 = pending()
        r = ssh("/tmp/longwork %s %s %s stress" % (api, secs, mode))
        print("%s %s %s: %s | pending ops %d" % (api, mode, secs, ([l for l in r.splitlines() if l.startswith("DONE")] or r.splitlines()[-2:] or [""])[0][:200], pending() - p0), flush=True)
        alive("%s-%s-%s" % (api, mode, secs))
    ssh("nohup /tmp/longwork cl 20 finish stress >/tmp/kill.log 2>&1 &")
    time.sleep(1); 
    for _ in range(90):   # wait for the calibration to end and the 20 s kernel to be running
        if "calibrated" in ssh("cat /tmp/kill.log", 20): break
        time.sleep(1)
    time.sleep(3)
    t = time.time(); ssh("killall -9 longwork")
    while ssh("ps ax | grep -c '[t]mp/longwork'", 40) not in ("0",) and time.time() - t < 90: time.sleep(1)
    print("kill -9 during 20 s kernel: process gone after %.1f s" % (time.time() - t), flush=True)
    print("after kill: glprobe", [l for l in ssh("/tmp/glprobe").splitlines() if "pixel" in l])
    print("after kill:", [l for l in ssh("/tmp/longwork cl 1 finish stress").splitlines() if l.startswith("DONE")])
    alive("kill")
    q(lambda m: m.screendump(out + "/%s-end.png" % osn))
    print("panic reports:", ssh("ls -t /Library/Logs/DiagnosticReports 2>/dev/null | grep -i panic | head -3"))
    ssh("sudo shutdown -h now"); vm.wait(120); print("shutdown rc", vm.returncode)
finally:
    if vm.poll() is None:
        try: q(lambda m: m.quit())
        except Exception: vm.terminate()
