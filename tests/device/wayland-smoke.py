#!/usr/bin/env python3
"""Boot the packaged launcher in the user's session environment on a private headless Wayland compositor (weston), i.e.
the GTK Wayland backend a desktop session uses.  Checks that QEMU stays up and the guest answers, then shuts it down.
usage: nix shell nixpkgs#weston -c python3 tests/device/wayland-smoke.py LAUNCHER DISK"""
import os, shutil, subprocess, sys, time
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
launcher, disk = sys.argv[1], sys.argv[2]
out = os.path.join(ROOT, "guest/work/window"); os.makedirs(out, exist_ok=True)
state = "/tmp/sbstate-wl"; shutil.rmtree(state, ignore_errors=True)
env = dict(os.environ)
for l in subprocess.run(["systemctl", "--user", "show-environment"], capture_output=True, text=True).stdout.splitlines():
    k, _, v = l.partition("=")
    if v.startswith("$'"): v = v[2:-1]
    if k != "PATH": env[k] = v
for k in ("DISPLAY", "XAUTHORITY", "IN_NIX_SHELL", "OVMF_FD", "QEMU", "GL_LIB", "GDK_BACKEND"):
    env.pop(k, None)
env.update(PATH="/run/current-system/sw/bin", WAYLAND_DISPLAY="sb-test-wl", SNOWBRIDGE_STATE=state, DISK=disk, EPHEMERAL="1", SSH_PORT="2299")
w = subprocess.Popen(["weston", "--backend=headless", "--socket=sb-test-wl", "--width=1600", "--height=1000", "--idle-time=0"],
                     stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
time.sleep(3)
log = open(out + "/wayland.log", "w")
vm = subprocess.Popen([launcher], env=env, cwd="/tmp", stdout=log, stderr=log)
SSH = ["ssh", "-i", ROOT + "/guest/work/ssh/id_rsa", "-p", "2299", "-o", "StrictHostKeyChecking=no", "-o", "UserKnownHostsFile=/dev/null",
       "-o", "HostKeyAlgorithms=+ssh-rsa", "-o", "PubkeyAcceptedAlgorithms=+ssh-rsa", "-o", "KexAlgorithms=+diffie-hellman-group14-sha1",
       "-o", "BatchMode=yes", "-o", "ConnectTimeout=8", "-o", "LogLevel=ERROR", "kiloscale@127.0.0.1"]
try:
    t0 = time.time()
    while time.time() - t0 < 240 and vm.poll() is None and subprocess.run(SSH + ["true"], capture_output=True).returncode:
        time.sleep(5)
    time.sleep(20)
    print("compositor alive:", w.poll() is None, " qemu alive:", vm.poll() is None, " guest:",
          subprocess.run(SSH + ["sw_vers -productVersion"], capture_output=True, text=True, timeout=60).stdout.strip())
    subprocess.run(SSH + ["sudo -n shutdown -h now"], capture_output=True, timeout=60)
    vm.wait(90); print("qemu exited", vm.returncode)
finally:
    if vm.poll() is None: subprocess.run(["pkill", "-f", "qemu-system.*" + state])
    w.terminate()
