#!/usr/bin/env python3
"""Boot SL N times on throw-away disk writes and count kernel panics.  Each boot is observed until ssh answers and then
up to uptime 150 s (the reported panic hit at 48 s); a boot without a healthy guest is screenshotted for inspection.
usage (inside nix develop, repo root, idle host): python3 tests/device/panic-rate.py [N=40]
Results: guest/work/panic-rate/results.tsv (boot, verdict, seconds) + <boot>.png for anything not OK."""
import os, subprocess, sys, time
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "guest", "common"))
import qmp
N = int(sys.argv[1]) if len(sys.argv) > 1 else 40
out = os.path.join(ROOT, "guest/work/panic-rate"); os.makedirs(out, exist_ok=True)
sock = "/tmp/sbpanic.qmp"
def guest(c):
    try:
        r = subprocess.run(["bash", ROOT + "/guest/opencl/ssh.sh", c], env=dict(os.environ, OS="sl", SSH_PORT="2299"),
                           capture_output=True, text=True, timeout=30)
        return r.stdout.strip() if r.returncode == 0 else None
    except subprocess.TimeoutExpired:
        return None
res = open(out + "/results.tsv", "a")
res.write("# start %s load %s\n" % (time.ctime(), open("/proc/loadavg").read().strip()))
for i in range(N):
    if os.path.exists(sock): os.unlink(sock)
    vm = subprocess.Popen(["bash", ROOT + "/guest/mac/run.sh"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                          env=dict(os.environ, OSNAME="sl", EPHEMERAL="1", SSH_PORT="2299", QMP=sock))
    t0 = time.time(); verdict = "NO-SSH"
    while time.time() - t0 < 330 and vm.poll() is None:
        time.sleep(10)
        if time.time() - t0 < 150:
            continue
        r = guest("ls /Library/Logs/DiagnosticReports 2>/dev/null | grep -i panic | grep -v 2026-12-12; "
                  "kextstat | grep VMsvga2Accel | awk '{print $7}'; sysctl -n hw.ncpu kern.bootargs; uptime")
        if r is not None:
            verdict = "PANIC-REPORT" if ".panic" in r else "OK"
            if i == 0: res.write("# guest: %s\n" % r.replace("\n", " | "))
            break
    if vm.poll() is not None:
        verdict = "QEMU-EXIT %s" % vm.returncode
    if verdict != "OK":
        try:
            q = qmp.QMP(sock, timeout=20); q.screendump("%s/%02d.png" % (out, i)); q.f.close(); q.s.close()
        except Exception as e:
            verdict += " (no screenshot: %s)" % e
    res.write("%d\t%s\t%d\n" % (i, verdict, time.time() - t0)); res.flush()
    print(i, verdict, flush=True)
    try:
        q = qmp.QMP(sock, timeout=10); q.quit()
    except Exception:
        vm.terminate()
    try: vm.wait(40)
    except subprocess.TimeoutExpired: vm.kill()
res.write("# end %s\n" % time.ctime())
