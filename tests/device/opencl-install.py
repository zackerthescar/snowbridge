#!/usr/bin/env python3
"""Install guest/opencl into a default disk (guest/images/<os>.qcow2) and verify it on the SnowBridge device.
usage (inside nix develop, repo root): python3 tests/device/opencl-install.py sl|lion   (no other VM on that disk)"""
import os, subprocess, sys, time
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "guest", "common"))
import qmp
osn = sys.argv[1]; port = "2299"
out = os.path.join(ROOT, "guest/work/ocl-default"); os.makedirs(out, exist_ok=True)
sock = "/tmp/sbocl-%s.qmp" % osn
if subprocess.run(["pgrep", "-f", "qemu-system.*guest/images/%s.qcow2" % osn], capture_output=True).returncode == 0:
    sys.exit("disk %s is in use" % osn)
SH = os.path.join(ROOT, "guest/opencl/ssh.sh")
env = dict(os.environ, OS=osn, SSH_PORT=port)
def ssh(c, t=120):
    try: r = subprocess.run(["bash", SH, c], env=env, capture_output=True, text=True, timeout=t)
    except subprocess.TimeoutExpired: return 124, "timeout"
    return r.returncode, (r.stdout + r.stderr).strip()
def wait_ssh(limit=600, settle=110):
    # SL's sshd is reloaded ~25-40 s after boot (sshfix) and answers slowly for a while: require a settled guest
    t0 = time.time(); time.sleep(settle); ok = 0
    while time.time() - t0 < limit:
        ok = ok + 1 if ssh("true", 30)[0] == 0 else 0
        if ok == 3: return
        time.sleep(5)
    sys.exit("no ssh")
if os.path.exists(sock): os.unlink(sock)
vm = subprocess.Popen(["bash", ROOT + "/guest/mac/run.sh"],
                      env=dict(os.environ, OSNAME=osn, EPHEMERAL="0", SSH_PORT=port, QMP=sock),
                      stdout=open("%s/%s.qemu.log" % (out, osn), "w"), stderr=subprocess.STDOUT)
def shot(name):
    q = qmp.QMP(sock, timeout=20); q.screendump("%s/%s-%s.png" % (out, osn, name)); q.f.close(); q.s.close()
try:
    wait_ssh()
    r = subprocess.run(["bash", ROOT + "/guest/opencl/install.sh", "install"], env=env, capture_output=True, text=True, timeout=1500)
    print("install rc", r.returncode); print((r.stdout + r.stderr)[-1500:], flush=True)
    if r.returncode: raise SystemExit("install failed")
    ssh("sudo shutdown -r now"); time.sleep(45); wait_ssh(); time.sleep(20)
    print(subprocess.run(["bash", ROOT + "/guest/opencl/install.sh", "status"], env=env, capture_output=True, text=True, timeout=200).stdout[-400:])
    subprocess.run(["bash", SH, "scp", ROOT + "/guest/work/opencl/cltest", "kiloscale@127.0.0.1:/tmp/"], env=env, check=True, timeout=120)
    for arch in ("x86_64", "i386"):
        rc, txt = ssh("arch -%s /tmp/cltest -g -b" % arch, 600)
        open("%s/%s-cltest-%s.txt" % (out, osn, arch), "w").write(txt)
        print(arch, "rc", rc, [l for l in txt.splitlines() if "RESULT" in l or "passed" in l or "FAIL" in l or "Device:" in l][-6:], flush=True)
    shot("desktop")
    ssh("open -a Chess"); time.sleep(20); shot("chess"); ssh("killall Chess"); time.sleep(3)
    saver = "/System/Library/Screen Savers/"
    for name, leaf in (("Arabesque", "Arabesque.qtz"), ("Flurry", "Flurry.saver")):
        ssh("defaults -currentHost write com.apple.screensaver moduleDict -dict moduleName %s path '%s%s' type -int %d"
            % (name, saver, leaf, 1 if leaf.endswith(".qtz") else 0))
        ssh("open /System/Library/Frameworks/ScreenSaver.framework/Resources/ScreenSaverEngine.app"); time.sleep(12)
        shot("saver-" + name)
        print(name, "saver running:", ssh("ps axo comm | grep -c '[S]creenSaverEngine'")[1], "log:",
              ssh("grep -i 'Unsupported configuration' /var/log/system.log | tail -1 | cut -c1-200")[1], flush=True)
        ssh("killall ScreenSaverEngine"); time.sleep(3)
    ssh("defaults -currentHost delete com.apple.screensaver moduleDict")
    print("panic reports:", ssh("ls /Library/Logs/DiagnosticReports 2>/dev/null | grep -c -i panic")[1])
    ssh("sync; sudo shutdown -h now")
    vm.wait(180); print("clean shutdown, qemu exit", vm.returncode)
finally:
    if vm.poll() is None:
        print("forcing guest shutdown"); ssh("sync; sudo shutdown -h now")
        try: vm.wait(120)
        except subprocess.TimeoutExpired: vm.terminate()
