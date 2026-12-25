#!/usr/bin/env python3
"""Run the packaged launcher (nix build .#sl) with its GTK window on a private Xvfb, type and click through X, and
verify in the guest.  Throw-away disk writes.  usage: window-test.py LAUNCHER DISK sl|lion
needs Xvfb, xdotool, import:  nix shell nixpkgs#xorg-server nixpkgs#xdotool nixpkgs#imagemagick -c python3 ..."""
import os, shutil, subprocess, sys, time
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
launcher, disk, osn = sys.argv[1], sys.argv[2], sys.argv[3]
out = os.path.join(ROOT, "guest/work/window"); os.makedirs(out, exist_ok=True)
state = "/tmp/sbstate-" + osn; shutil.rmtree(state, ignore_errors=True)
SSH = ["ssh", "-i", ROOT + "/guest/work/ssh/id_rsa", "-p", "2299", "-o", "StrictHostKeyChecking=no", "-o", "UserKnownHostsFile=/dev/null",
       "-o", "HostKeyAlgorithms=+ssh-rsa", "-o", "PubkeyAcceptedAlgorithms=+ssh-rsa", "-o", "KexAlgorithms=+diffie-hellman-group14-sha1",
       "-o", "BatchMode=yes", "-o", "ConnectTimeout=8", "-o", "LogLevel=ERROR", "kiloscale@127.0.0.1"]
def ssh(c):
    try: r = subprocess.run(SSH + [c], capture_output=True, text=True, timeout=60)
    except subprocess.TimeoutExpired: return 1, "timeout"
    return r.returncode, (r.stdout + r.stderr).strip()
# the user's real session environment (NixOS exports LD_LIBRARY_PATH etc.; a clean env hid a launch failure), only the
# display redirected to the private X server so nothing appears on the desktop
env = dict(os.environ)
for l in subprocess.run(["systemctl", "--user", "show-environment"], capture_output=True, text=True).stdout.splitlines():
    k, _, v = l.partition("=")
    if v.startswith("$'"):
        v = v[2:-1]
    if k != "PATH":
        env[k] = v
for k in ("WAYLAND_DISPLAY", "XAUTHORITY", "IN_NIX_SHELL", "OVMF_FD", "QEMU", "GL_LIB"):
    env.pop(k, None)
env.update(PATH="/run/current-system/sw/bin", DISPLAY=":99", GDK_BACKEND="x11", SNOWBRIDGE_STATE=state, DISK=disk,
           EPHEMERAL="1", SSH_PORT="2299")
print("LD_LIBRARY_PATH in launch env:", env.get("LD_LIBRARY_PATH", "<unset>")[:200], flush=True)
x = subprocess.Popen(["Xvfb", ":99", "-screen", "0", "1600x1000x24", "-nolisten", "tcp"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
time.sleep(2)
log = open("%s/%s.log" % (out, osn), "w")
vm = subprocess.Popen([launcher], env=env, cwd="/tmp", stdout=log, stderr=log)
xenv = {k: v for k, v in os.environ.items() if k != "WAYLAND_DISPLAY"}; xenv["DISPLAY"] = ":99"
def xdo(*a): return subprocess.run(["xdotool", *a], env=xenv, capture_output=True, text=True).stdout.strip()
def grab(name):
    subprocess.run(["import", "-window", "root", "%s/%s-%s.png" % (out, osn, name)], env=xenv)
try:
    t0 = time.time()
    while time.time() - t0 < 300 and vm.poll() is None and ssh("true")[0]: time.sleep(5)
    print("ssh up after %ds" % (time.time() - t0), "vm alive:", vm.poll() is None, flush=True)
    time.sleep(60)
    win = sorted(xdo("search", "--onlyvisible", "--name", ".").split(),
                 key=lambda w: -int(dict(l.split("=") for l in xdo("getwindowgeometry", "--shell", w).split()).get("WIDTH", 0)))
    print("window:", win[:1], xdo("getwindowgeometry", win[0]) if win else None)
    grab("desktop")
    ssh("open -a Terminal"); time.sleep(10)
    if win:
        xdo("windowfocus", win[0])
        xdo("mousemove", "--window", win[0], "1200", "400"); time.sleep(1)   # hover only: a click would take focus from Terminal
        xdo("type", "--delay", "200", "echo typed-through-the-window > /tmp/typed"); xdo("key", "Return"); time.sleep(3)
        print("keyboard:", ssh("cat /tmp/typed")[1])
        grab("typed")
        # mouse: click the Apple menu (top left of the guest picture) and capture the open menu
        g = dict(l.split("=") for l in xdo("getwindowgeometry", "--shell", win[0]).split())
        top = int(g["HEIGHT"]) - (800)   # GTK menubar above the 1280x800 guest picture, if shown
        xdo("mousemove", "--window", win[0], "20", str(max(top, 0) + 10), "click", "1"); time.sleep(2)
        grab("applemenu"); xdo("key", "Escape")
    print("guest:", ssh("sysctl -n hw.ncpu; system_profiler SPDisplaysDataType | grep -E 'Resolution'")[1].split("\n"))
    ssh("sudo -n shutdown -h now")
    try: vm.wait(90); print("guest shutdown -> qemu exited", vm.returncode)
    except subprocess.TimeoutExpired: print("qemu still running after guest shutdown")
finally:
    if vm.poll() is None:
        subprocess.run(["pkill", "-f", "qemu-system.*" + state])
    x.terminate()
