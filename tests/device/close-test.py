#!/usr/bin/env python3
"""Give up a context / process while its stream is still executing 20 s (SNOWBRIDGE_TEST_SLOW_OP=line_stipple) of work,
with an mmap stress thread: exit(), kill -9, CGLDestroyContext without finish, guest reboot meanwhile.
usage (inside nix develop): python3 tests/device/close-test.py sl|lion [kext dir]"""
import os, subprocess, sys, time, threading
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "guest", "common"))
import qmp
osn = sys.argv[1]; kext = os.path.abspath(sys.argv[2] if len(sys.argv) > 2 else os.path.join(ROOT, "guest/work/kext"))
out = os.path.join(ROOT, "guest/work/close-test"); os.makedirs(out, exist_ok=True)
sock = "/tmp/sbclose.qmp"; env = dict(os.environ, OS=osn, SSH_PORT="2299"); SH = ROOT + "/guest/opencl/ssh.sh"
def ssh(c, t=200):
    try: r = subprocess.run(["bash", SH, c], env=env, capture_output=True, text=True, timeout=t)
    except subprocess.TimeoutExpired: return "TIMEOUT"
    return (r.stdout + r.stderr).strip()
def q(fn):
    m = qmp.QMP(sock, timeout=30)
    try: return fn(m)
    finally: m.f.close(); m.s.close()
def pending():
    def f(m):
        for parent in ("/machine/peripheral-anon", "/machine/peripheral"):
            for c in m.cmd("qom-list", path=parent):
                try: return m.cmd("qom-get", path=parent + "/" + c["name"], property="x-gl-async-pending")
                except Exception: pass
    return q(f)
def wait_ssh(first=100):
    time.sleep(first); ok = 0; t0 = time.time()
    while ok < 3 and time.time() - t0 < 400:
        ok = ok + 1 if ssh("echo y", 30) == "y" else 0; time.sleep(5)
    if ok < 3:
        q(lambda m: m.screendump(out + "/%s-nossh.png" % osn)); sys.exit("no ssh")
def probe(tag):
    """UI/VM liveness while the close is pending: QMP screendump (needs the BQL) and another process's GL."""
    t = time.time(); q(lambda m: m.screendump("/tmp/sbclose.ppm")) ; a = time.time() - t
    t = time.time(); r = ssh("/tmp/glprobe", 60); b = time.time() - t
    print("  probe %s: screendump %.2f s, other GL process %.1f s %s" % (tag, a, b, "ok" if "glError=0x0" in r else r[-200:]), flush=True)
if os.path.exists(sock): os.unlink(sock)
vmenv = dict(os.environ, OSNAME=osn, EPHEMERAL="1", SSH_PORT="2299", QMP=sock, SMP="2", SB_ACCEL_KEXT=kext,
             SNOWBRIDGE_TEST_SLOW_OP="line_stipple:20000")
vm = subprocess.Popen(["bash", ROOT + "/guest/mac/run.sh"], env=vmenv, stdout=open(out + "/%s-qemu.log" % osn, "w"), stderr=subprocess.STDOUT)
try:
    wait_ssh()
    print("kext:", ssh("kextstat | grep VMsvga2Accel | awk '{print $7}'").splitlines()[-1], flush=True)
    subprocess.run(["bash", SH, "scp", ROOT + "/.build/dev/closework", ROOT + "/.build/dev/glprobe", "kiloscale@127.0.0.1:/tmp/"], env=env, check=True, timeout=120)
    for mode in ("destroy", "exit"):
        res = {}; p0 = pending(); t = time.time()
        th = threading.Thread(target=lambda: res.update(r=ssh("/tmp/closework " + mode))); th.start()
        time.sleep(5); probe(mode); th.join()
        print("%s: ssh returned after %.1f s | %s | pending +%d" % (mode, time.time() - t, res["r"].replace("\n", " / ")[-220:], pending() - p0), flush=True)
    ssh("nohup /tmp/closework sleep >/tmp/c.log 2>&1 &"); time.sleep(4)
    t = time.time(); ssh("killall -9 closework")
    probe("kill")
    while ssh("ps ax | grep -c '[t]mp/closework'", 40) != "0" and time.time() - t < 90: time.sleep(1)
    print("kill -9 with work queued: gone after %.1f s | %s" % (time.time() - t, ssh("cat /tmp/c.log").replace("\n", " / ")[-160:]), flush=True)
    print("panics:", ssh("ls -t /Library/Logs/DiagnosticReports 2>/dev/null | grep -i panic | head -2"))
    ssh("nohup /tmp/closework exit >/tmp/c.log 2>&1 &"); time.sleep(3)
    t = time.time(); ssh("sudo shutdown -r now"); time.sleep(20)
    wait_ssh(60)
    print("reboot with work queued: ssh back after %.0f s; glprobe %s" % (time.time() - t,
          "ok" if (subprocess.run(["bash", SH, "scp", ROOT + "/.build/dev/glprobe", "kiloscale@127.0.0.1:/tmp/"], env=env, timeout=120) and "glError=0x0" in ssh("/tmp/glprobe")) else "FAIL"), flush=True)
    q(lambda m: m.screendump(out + "/%s-end.png" % osn))
    print("panics:", ssh("ls -t /Library/Logs/DiagnosticReports 2>/dev/null | grep -i panic | head -2"))
    ssh("sudo shutdown -h now"); vm.wait(120); print("shutdown rc", vm.returncode)
finally:
    if vm.poll() is None:
        try: q(lambda m: m.quit())
        except Exception: vm.terminate()
