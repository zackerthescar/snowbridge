#!/usr/bin/env python3
"""Install the current guest userland payload (incl. patched GL library) into a default disk and verify it.
usage (inside nix develop): python3 tests/device/disk-update.py sl|lion   (no other VM on that disk)"""
import os, subprocess, sys, time
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "guest", "common"))
import qmp
osn = sys.argv[1]; sock = "/tmp/sbdisk.qmp"
out = os.path.join(ROOT, "guest/work/disk-update"); os.makedirs(out, exist_ok=True)
env = dict(os.environ, OS=osn, SSH_PORT="2299"); SH = ROOT + "/guest/opencl/ssh.sh"
def ssh(c, t=120):
    try: r = subprocess.run(["bash", SH, c], env=env, capture_output=True, text=True, timeout=t)
    except subprocess.TimeoutExpired: return "timeout"
    return (r.stdout + r.stderr).strip()
def shot(name):
    q = qmp.QMP(sock, timeout=20); q.screendump("%s/%s-%s.png" % (out, osn, name)); q.f.close(); q.s.close()
def wait_ssh():
    time.sleep(100); ok = 0; t0 = time.time()
    while ok < 3 and time.time() - t0 < 500:
        ok = ok + 1 if ssh("echo y", 30) == "y" else 0; time.sleep(5)
    if ok < 3: sys.exit("no ssh")
if subprocess.run(["pgrep", "-f", "qemu-system.*guest/images/%s.qcow2" % osn], capture_output=True).returncode == 0:
    sys.exit("disk in use")
if os.path.exists(sock): os.unlink(sock)
vm = subprocess.Popen(["bash", ROOT + "/guest/mac/run.sh"], env=dict(os.environ, OSNAME=osn, EPHEMERAL="0", SSH_PORT="2299", QMP=sock),
                      stdout=open("%s/%s.log" % (out, osn), "w"), stderr=subprocess.STDOUT)
try:
    wait_ssh()
    r = subprocess.run(["python3", ROOT + "/guest/mac/install-payload.py", "--os", osn, "--port", "2299"], capture_output=True, text=True, timeout=300)
    print("install", r.returncode, (r.stdout + r.stderr).strip()[-400:])
    ssh("sudo shutdown -r now"); time.sleep(40); wait_ssh()
    subprocess.run(["bash", SH, "scp", ROOT + "/.build/dev/glprobe", ROOT + "/.build/dev/sigreent", "kiloscale@127.0.0.1:/tmp/"], env=env, check=True, timeout=120)
    print("glprobe:", [l for l in ssh("/tmp/glprobe").splitlines() if "RENDERER" in l or "pixel" in l])
    print("sigreent gpu quit:", ssh("/tmp/sigreent gpu quit", 60)[-200:])
    ssh("open -a Chess"); time.sleep(20); shot("chess"); ssh("killall Chess"); time.sleep(3); shot("desktop")
    print("kext:", ssh("kextstat | grep VMsvga2Accel | awk '{print $6,$7}'").splitlines()[-1:], "panics:", ssh("ls /Library/Logs/DiagnosticReports 2>/dev/null | grep -c -i panic").splitlines()[-1:])
    ssh("sync; sudo shutdown -h now"); vm.wait(180); print("clean shutdown", vm.returncode)
finally:
    if vm.poll() is None:
        ssh("sync; sudo shutdown -h now")
        try: vm.wait(120)
        except subprocess.TimeoutExpired: vm.terminate()
