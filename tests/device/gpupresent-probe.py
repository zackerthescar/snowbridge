#!/usr/bin/env python3
"""Boot a guest with GPU_PRESENT=1 (throw-away), screenshot it over time and collect guest + executor logs.
usage (inside nix develop): python3 tests/device/gpupresent-probe.py sl|lion [label]"""
import os, subprocess, sys, time
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "guest", "common"))
import qmp
osn = sys.argv[1]; label = sys.argv[2] if len(sys.argv) > 2 else "gpupresent"
out = os.path.join(ROOT, "guest/work/gpupresent/%s-%s" % (osn, label)); os.makedirs(out, exist_ok=True)
sock = "/tmp/sbgp.qmp"; env = dict(os.environ, OS=osn, SSH_PORT="2299"); SH = ROOT + "/guest/opencl/ssh.sh"
def ssh(c, t=60):
    try: r = subprocess.run(["bash", SH, c], env=env, capture_output=True, text=True, timeout=t)
    except subprocess.TimeoutExpired: return "TIMEOUT"
    return (r.stdout + r.stderr).strip()
def shot(name):
    m = qmp.QMP(sock, timeout=20); m.screendump("%s/%s.png" % (out, name)); m.f.close(); m.s.close()
if os.path.exists(sock): os.unlink(sock)
vm = subprocess.Popen(["bash", ROOT + "/guest/mac/run.sh"], stdout=open(out + "/qemu.log", "w"), stderr=subprocess.STDOUT,
                      env=dict(os.environ, OSNAME=osn, EPHEMERAL="1", SSH_PORT="2299", QMP=sock, GPU_PRESENT="1",
                               SNOWBRIDGE_GL_TRACE=out + "/host-trace.log"))
try:
    t0 = time.time(); ok = 0
    while time.time() - t0 < 300:
        time.sleep(10)
        if time.time() - t0 > 90:
            ok = ok + 1 if ssh("echo y", 20) == "y" else 0
            if ok >= 3: break
    print("ssh ok:", ok >= 3, "after %ds" % (time.time() - t0))
    time.sleep(20); shot("late")
    if ok >= 3:
        print(ssh("ps axo pcpu,state,comm | egrep 'WindowServer|loginwindow|Finder|Dock' | grep -v egrep"))
        open(out + "/system.log", "w").write(ssh("sudo -n cat /var/log/system.log /var/log/kernel.log 2>/dev/null | grep -i -E 'vmsvga|vim|WindowServer|CoreAnimation|GPU|GL|accel|present' | tail -200", 60))
        open(out + "/kext.log", "w").write(ssh("sudo -n cat /var/log/kernel.log | grep -E 'IOSF|IOAC|IO2D' | tail -4000; sudo -n dmesg | grep -E 'IOSF|IOAC' | tail -500", 90))
        print(ssh("ioreg -l -w0 | grep -E 'AccelCaps|VIMDirectGL|IOAccelTypes|IOGLBundleName|IOSurface' | head -12"))
    shot("end")
    ssh("sudo -n shutdown -h now"); vm.wait(60)
finally:
    if vm.poll() is None:
        try: m = qmp.QMP(sock, timeout=10); m.quit()
        except Exception: vm.terminate()
