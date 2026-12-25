#!/usr/bin/env python3
"""Boot a guest with a chosen VMsvga2Accel and run the smoke set + the stale-window repro (throw-away disk writes).
usage (inside nix develop): python3 tests/device/kext-smoke.py sl|lion vim|<build.py out dir> [--dtrace]
Checks: kext UUID loaded, GL probe, cltest (64 bit), menu bar colour, Chess, 10x paint-kill-then-never-draw, panics."""
import os, re, subprocess, sys, time
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "guest", "common"))
import qmp
from PIL import Image
osn, kext = sys.argv[1], sys.argv[2]
label = os.path.basename(kext.rstrip("/"))
out = os.path.join(ROOT, "guest/work/kext-test/%s-%s" % (osn, label)); os.makedirs(out, exist_ok=True)
sock = "/tmp/sbkext.qmp"
env = dict(os.environ, OS=osn, SSH_PORT="2299")
SH = ROOT + "/guest/opencl/ssh.sh"
def ssh(c, t=120):
    try: r = subprocess.run(["bash", SH, c], env=env, capture_output=True, text=True, timeout=t)
    except subprocess.TimeoutExpired: return 124, "timeout"
    return r.returncode, (r.stdout + r.stderr).strip()
def put(src, dst): subprocess.run(["bash", SH, "scp", src, "kiloscale@127.0.0.1:" + dst], env=env, check=True, timeout=120)
if os.path.exists(sock): os.unlink(sock)
vmenv = dict(os.environ, OSNAME=osn, EPHEMERAL="1", SSH_PORT="2299", QMP=sock)
if kext != "vim": vmenv["SB_ACCEL_KEXT"] = os.path.abspath(kext)
else: vmenv["SB_ACCEL_KEXT"] = "vim"
vm = subprocess.Popen(["bash", ROOT + "/guest/mac/run.sh"], env=vmenv, stdout=open(out + "/qemu.log", "w"), stderr=subprocess.STDOUT)
def shot(name):
    q = qmp.QMP(sock, timeout=20); q.screendump("%s/%s.png" % (out, name)); q.f.close(); q.s.close()
    return Image.open("%s/%s.png" % (out, name)).convert("RGB")
def fractions(im):
    px = list(im.resize((320, 200), Image.NEAREST).get_flattened_data()); n = len(px)
    return (sum(1 for r, g, b in px if r > 200 and b > 200 and g < 60) / n, sum(1 for r, g, b in px if max(r, g, b) < 12) / n)
try:
    t0 = time.time(); time.sleep(100); ok = 0
    while time.time() - t0 < 600 and ok < 3:
        ok = ok + 1 if ssh("true", 30)[0] == 0 else 0
        time.sleep(5)
    if ok < 3:
        shot("no-ssh"); sys.exit("no ssh (see no-ssh.png)")
    print("boot ok, ssh after %ds" % (time.time() - t0))
    time.sleep(15)
    loaded = ssh("kextstat | grep -i vmsvga2accel | awk '{print $6, $7}'")[1].splitlines()
    loaded = [l for l in loaded if "VMsvga2Accel" in l]
    print("kextstat:", loaded or "ACCELERATOR NOT LOADED")
    if not loaded:
        ssh("sudo shutdown -h now"); vm.wait(120); sys.exit(1)
    put(ROOT + "/.build/dev/glprobe", "/tmp/glprobe"); put(ROOT + "/guest/work/opencl/cltest", "/tmp/cltest")
    put(ROOT + "/tests/guest-gl/nodraw.py", "/tmp/nodraw.py")
    print("glprobe:", [l for l in ssh("/tmp/glprobe")[1].splitlines() if "RENDERER" in l or "pixel" in l])
    print("cltest:", [l for l in ssh("arch -x86_64 /tmp/cltest -g -b", 600)[1].splitlines() if "RESULT" in l])
    im = shot("desktop"); bar = list(im.crop((300, 2, 900, 18)).get_flattened_data())
    print("menu bar mean:", [round(sum(p[i] for p in bar) / len(bar)) for i in range(3)])
    ssh("open -a Chess"); time.sleep(20); shot("chess"); ssh("killall Chess"); time.sleep(4)
    if "--dtrace" in sys.argv:
        ssh("cat > /tmp/sites.d <<'E'\nfbt::*inTaskWithPhysicalMask*:entry, fbt::*inTaskWithOptions*:entry, fbt::*createMappingInTask*:entry { @[probefunc, execname, stack(6)] = count(); }\ntick-30s { exit(0); }\nE\nsudo -n sh -c 'dtrace -q -s /tmp/sites.d > /tmp/sites.txt 2>&1 &'")
        time.sleep(5)
    results = []
    for i in range(10):
        # a process that leaves pixels in guest window backings, killed; then a window that presents without drawing
        ssh("open -a Chess"); time.sleep(10); ssh("killall -9 Chess"); time.sleep(4)
        ssh("nohup python /tmp/nodraw.py 7 >/tmp/nodraw.log 2>&1 &"); time.sleep(4)
        im = shot("nodraw-%d" % i); black = fractions(im)[1]
        results.append(round(1 - black, 3)); time.sleep(5)
    print("stale (non-black fraction of a never-drawn window) x10:", results)
    errors = ssh("tail -3 /tmp/nodraw.log")[1][-300:]
    print("errors:", errors or "none", "(results INVALID)" if "Error" in errors else "")
    if "--dtrace" in sys.argv:
        print("dtrace sites:\n" + ssh("cat /tmp/sites.txt")[1][-3000:])
    print("panic reports:", ssh("ls /Library/Logs/DiagnosticReports 2>/dev/null | grep -c -i panic")[1])
    ssh("sudo shutdown -h now"); vm.wait(120)
finally:
    if vm.poll() is None:
        try:
            q = qmp.QMP(sock, timeout=10); q.quit()
        except Exception:
            vm.terminate()
