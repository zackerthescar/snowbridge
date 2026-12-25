#!/usr/bin/env python3
"""Compare accelerator kexts on a throw-away boot (-snapshot) of a disk that has OpenArena in ~/oa (default: the app-test
overlay, read only).  Per arm: install the current userland payload (incl. patched GL library), display latency,
Core Image set, OpenArena timedemo (guest/... same command as tests/guest-gl/fpsab.py), Chess + menu bar, and on the last
arm three SIGTERM kills of full-screen OpenArena.  usage (nix develop): python3 tests/device/kext-accept.py [disk]"""
import os, re, subprocess, sys, time
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "guest", "common"))
import qmp
DISK = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "guest/work/apps/sl.qcow2")
out = os.path.join(ROOT, "guest/work/kext-test/accept"); os.makedirs(out, exist_ok=True)
sock = "/tmp/sbacc.qmp"
env = dict(os.environ, OS="sl", SSH_PORT="2299")
SH = ROOT + "/guest/opencl/ssh.sh"
src = open(ROOT + "/tests/guest-gl/fpsab.py").read()
exec(src[src.index("OA = ("):src.index("XON = (")])
def ssh(c, t=120):
    try: r = subprocess.run(["bash", SH, c], env=env, capture_output=True, text=True, timeout=t)
    except subprocess.TimeoutExpired: return "timeout"
    return (r.stdout + r.stderr).strip()
def q(fn):
    m = qmp.QMP(sock, timeout=20)
    try: return fn(m)
    finally: m.f.close(); m.s.close()
def dump(path, fmt="png"): q(lambda m: m.cmd("screendump", filename=path, format=fmt))
def frame():
    dump("/tmp/sbacc.ppm", "ppm"); return open("/tmp/sbacc.ppm", "rb").read()
OALOG = '"$HOME/Library/Application Support/OpenArena/baseoa/qconsole.log"'
def timedemo():
    ssh("rm -f %s; %s" % (OALOG, OA % (0, 1024, 640)))
    t0 = time.time()
    while time.time() - t0 < 600:
        time.sleep(10)
        m = re.search(r"seconds:? ([0-9.]+) fps", ssh("grep -hE 'seconds:? [0-9.]+ fps' %s | tail -1" % OALOG))
        if m: break
    ssh("killall -9 openarena.ub; sleep 3")
    return float(m.group(1)) if m else None
arms = [("vim", "vim"), ("zero", "")]
for name, choice in arms:
    print("=================== arm", name, flush=True)
    if os.path.exists(sock): os.unlink(sock)
    vmenv = dict(os.environ, OSNAME="sl", DISK=DISK, EPHEMERAL="1", SSH_PORT="2299", QMP=sock)
    if choice: vmenv["SB_ACCEL_KEXT"] = choice
    else: vmenv.pop("SB_ACCEL_KEXT", None)
    vm = subprocess.Popen(["bash", ROOT + "/guest/mac/run.sh"], env=vmenv, stdout=open(out + "/qemu-%s.log" % name, "w"), stderr=subprocess.STDOUT)
    try:
        t0 = time.time(); time.sleep(100); ok = 0
        while time.time() - t0 < 600 and ok < 3:
            ok = ok + 1 if ssh("echo y", 30) == "y" else 0; time.sleep(5)
        if ok < 3: dump(out + "/nossh-%s.png" % name); print("NO SSH"); continue
        print("kext:", [l for l in ssh("kextstat | grep VMsvga2Accel | awk '{print $6,$7}'").splitlines() if "Accel" in l])
        r = subprocess.run(["python3", ROOT + "/guest/mac/install-payload.py", "--os", "sl", "--port", "2299"], capture_output=True, text=True, timeout=300)
        print("payload:", r.returncode, [l for l in (r.stdout + r.stderr).splitlines() if "patch" in l.lower() or "installed" in l or "ERROR" in l])
        ssh("killall -9 openarena.ub xonotic-osx-sdl-bin 2>/dev/null; open /Applications"); time.sleep(8)
        lat = []
        for i in range(10):
            key = "1" if i % 2 == 0 else "2"
            a = frame(); t = time.time(); q(lambda m: m.press("meta_l", key, hold=0.05))
            while frame() == a and time.time() - t < 10: pass
            lat.append(round(time.time() - t, 2)); time.sleep(1.5)
        print("latency s:", lat)
        subprocess.run(["bash", SH, "scp", ROOT + "/tests/guest-gl/cifilters.py", "kiloscale@127.0.0.1:/tmp/"], env=env, check=True, timeout=60)
        ci = ssh("cd /tmp && arch -x86_64 python cifilters.py /tmp/ciout 2>&1", 900)
        open(out + "/ci-%s.txt" % name, "w").write(ci)
        means = [float(x) for x in re.findall(r" mean +([0-9.]+) +max", ci)]
        print("CI:", len(means), "runs,", sum(1 for x in means if x <= 1), "within 1 level;", "INVALID", ci.count("INVALID"), ";", ci.splitlines()[-1][:120])
        print("timedemo fps:", [timedemo() for _ in range(2)])
        ssh("open -a Chess"); time.sleep(15); dump(out + "/chess-%s.png" % name); ssh("killall Chess"); time.sleep(3)
        dump(out + "/desktop-%s.png" % name)
        if name == "zero":
            for i in range(3):
                ssh("open ~/oa/OpenArena.app --args +set r_fullscreen 1 +set r_mode -1 +set r_customwidth 1280 +set r_customheight 800 +set s_initsound 0 +set com_introPlayed 1 +devmap oa_dm1 +addbot sarge 3")
                time.sleep(30); ssh("killall openarena.ub"); time.sleep(10)
                left = ssh("ps ax -o command | grep -c '[o]penarena[.]ub'")
                dump(out + "/term-%d.png" % i)
                print("SIGTERM %d: processes left %s" % (i, left))
                ssh("killall -9 openarena.ub 2>/dev/null"); time.sleep(3)
        print("panic reports:", ssh("ls /Library/Logs/DiagnosticReports 2>/dev/null | grep -c -i panic"))
        ssh("sudo shutdown -h now"); vm.wait(120)
    except Exception as e:
        print("arm failed:", repr(e))
    finally:
        if vm.poll() is None:
            try: q(lambda m: m.quit())
            except Exception: vm.terminate()
