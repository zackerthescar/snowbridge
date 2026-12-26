#!/usr/bin/env python3
"""advance.py through the gl-present consumer, with the device's frame counters sampled while it runs.
usage (inside nix develop): python3 tests/device/present-e2e.py sl|lion TRIALS TAG [ENV=V ...]"""
import os, subprocess, sys, threading, time
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "guest", "common"))
import qmp
osn, trials, tag = sys.argv[1], sys.argv[2], sys.argv[3]
A = ROOT + "/guest/work/device"
subprocess.run([ROOT + "/tests/device/devapps.sh", osn, "-global", "vmware-svga.gl-present=on"], check=True)
sock = A + "/%s.qmp" % osn
last = {}
stop = threading.Event()
def sample():
    while not stop.wait(5):
        try:
            q = qmp.QMP(sock, timeout=5)
            try:
                for ch in q.cmd("qom-list", path="/machine/peripheral-anon"):
                    try:
                        for n in ("frames", "dropped", "fallbacks"):
                            last[n] = q.cmd("qom-get", path="/machine/peripheral-anon/" + ch["name"], property="x-gl-present-" + n)
                        break
                    except RuntimeError: pass
            finally: q.f.close(); q.s.close()
        except Exception: pass
th = threading.Thread(target=sample); th.start()
try:
    r = subprocess.run(["python3", ROOT + "/tests/guest-gl/advance.py", osn, A + "/snap/lib.built", trials, tag,
                        "SSH_PORT=2299", "GPU_PRESENT=1"] + sys.argv[4:], env=dict(os.environ, APPS_DIR=A, SNAP=A + "/snap"))
finally:
    stop.set(); th.join()
print("device counters (last sample):", last)
log = open(A + "/advance/%s/qemu.log" % tag, errors="replace").read()
print("\n".join(l for l in log.splitlines() if "gl-present" in l or "present" in l.lower())[-800:])
