#!/usr/bin/env python3
"""Boot a guest N times with a given vCPU count (throw-away disk writes) and check it: ssh, hw.ncpu, idle host CPU,
CPU load on every vCPU, GL renderer (tests/device/glprobe.c if built), screenshot.
usage (inside nix develop, repo root): python3 tests/device/smp-test.py sl|lion SMP BOOTS"""
import os, subprocess, sys, time
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "guest", "common"))
import qmp
osn, smp, boots = sys.argv[1], sys.argv[2], int(sys.argv[3])
out = os.path.join(ROOT, "guest/work/smp"); os.makedirs(out, exist_ok=True)
sock = os.path.join(out, "qmp.sock")
SSHOPTS = ["-i", ROOT + "/guest/work/ssh/id_rsa", "-o", "StrictHostKeyChecking=no", "-o", "UserKnownHostsFile=/dev/null",
           "-o", "HostKeyAlgorithms=+ssh-rsa", "-o", "PubkeyAcceptedAlgorithms=+ssh-rsa",
           "-o", "KexAlgorithms=+diffie-hellman-group14-sha1", "-o", "BatchMode=yes", "-o", "ConnectTimeout=8",
           "-o", "LogLevel=ERROR"]
def ssh(cmd, timeout=90):
    r = subprocess.run(["ssh", *SSHOPTS, "-p", "2299", "kiloscale@127.0.0.1", cmd], capture_output=True, text=True, timeout=timeout)
    return r.returncode, (r.stdout + r.stderr).strip()
def host_cpu(pid, secs=20):
    def ticks():
        f = open("/proc/%d/stat" % pid).read(); f = f[f.rindex(")") + 2:].split(); return int(f[11]) + int(f[12])
    a = ticks(); time.sleep(secs); return (ticks() - a) / secs / os.sysconf("SC_CLK_TCK") * 100
for i in range(boots):
    if os.path.exists(sock): os.unlink(sock)
    env = dict(os.environ, OSNAME=osn, SMP=smp, EPHEMERAL="1", SSH_PORT="2299", QMP=sock, NO_SCOPE="0")
    log = open("%s/%s-smp%s-%d.qemu.log" % (out, osn, smp, i), "w")
    p = subprocess.Popen(["bash", ROOT + "/guest/mac/run.sh"], env=env, stdout=log, stderr=log)
    t0 = time.time(); up = False
    while time.time() - t0 < 300 and p.poll() is None:
        try:
            if ssh("true", 20)[0] == 0: up = True; break
        except subprocess.TimeoutExpired: pass
        time.sleep(5)
    tag = "%s smp=%s boot %d:" % (osn, smp, i)
    print(tag, "ssh up after %ds" % (time.time() - t0) if up else "NO SSH", flush=True)
    if up:
        time.sleep(60)
        pid = int(subprocess.check_output(["pgrep", "-f", "qemu-system.*" + sock]).split()[0])
        print(tag, "ncpu/panics:", ssh("sysctl -n hw.ncpu; ls /Library/Logs/DiagnosticReports 2>/dev/null | grep -c -i panic")[1].split(), flush=True)
        print(tag, "idle host CPU %.0f%%" % host_cpu(pid), flush=True)
        ssh("for n in $(jot %s); do (yes >/dev/null &) ; done" % smp)
        print(tag, "host CPU with %s busy loops: %.0f%%" % (smp, host_cpu(pid)), flush=True)
        ssh("killall yes")
        probe = ROOT + "/.build/dev/glprobe"
        if os.path.exists(probe):
            subprocess.run(["scp", "-O", *SSHOPTS, "-P", "2299", probe, "kiloscale@127.0.0.1:/tmp/glprobe"], capture_output=True, timeout=60)
            print(tag, "\n".join(l for l in ssh("/tmp/glprobe")[1].splitlines() if "RENDERER" in l or "pixel" in l), flush=True)
    try:
        q = qmp.QMP(sock, timeout=20); q.screendump("%s/%s-smp%s-%d.png" % (out, osn, smp, i)); q.quit()
    except Exception as e:
        print(tag, "qmp:", e)
    try: p.wait(40)
    except subprocess.TimeoutExpired: p.kill()
