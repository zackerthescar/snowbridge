#!/usr/bin/env python3
"""fpsab.py ROUNDS NAME=LIB[:ENV=V] ... : A/B game frame rates of executor builds with engine timedemos (same camera every run).
Each (round, arm, config) is one boot of the app VM with LIB copied over guest/work/apps/snap/libsnowbridge-host.so;
arm order alternates between rounds. Configs: sl (OpenArena window + Xonotic), sl1440 (OpenArena full screen), lion.
Run inside nix develop after `vm.sh snap`. Appends to guest/work/apps/fpsab.csv."""
import os, re, shutil, subprocess, sys, time
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
W = os.path.join(ROOT, "guest", "work", "apps")
VM = os.path.join(ROOT, "tests/guest-gl/vm.sh")
SNAPSO = os.path.join(W, "snap", "libsnowbridge-host.so")

def ssh(env, cmd, timeout=60):
    try:
        r = subprocess.run([VM, "ssh", cmd], capture_output=True, timeout=timeout, env=env)
        return r.returncode, r.stdout.decode(errors="replace")
    except subprocess.TimeoutExpired:
        return 124, ""

OA = ("open ~/oa/OpenArena.app --args +set r_fullscreen %d +set r_mode -1 +set r_customwidth %d +set r_customheight %d "
      "+set s_initsound 0 +set com_introPlayed 1 +set com_maxfps 1000 +set r_swapInterval 0 +set timedemo 1 +demo demo088-test1")
XON = ("open ~/Xonotic/Xonotic.app --args -basedir /Users/kiloscale/Xonotic +vid_fullscreen 0 +vid_width 1024 +vid_height 640 "
       "+vid_desktopfullscreen 0 +vid_vsync 0 +snd_initialize 0 -benchmark demos/the-big-keybench")

def timedemo(env, cmd, proc, pattern, limit):
    """Start the game, wait for its result line in system.log, kill it. Returns (fps or None, the line)."""
    ssh(env, "sudo sh -c ': > /var/log/system.log'; sudo killall -HUP syslogd; " + cmd)
    t0 = time.time(); got = None; line = ""
    while time.time() - t0 < limit:
        time.sleep(10)
        rc, out = ssh(env, "grep -E '%s' /var/log/system.log | tail -1" % pattern)
        m = re.search(pattern.replace("[0-9.]+", "([0-9.]+)", 1), out)
        if m:
            got, line = float(m.group(1)), out.strip().split("]: ", 1)[-1][:160]; break
    ssh(env, "killall -9 %s; sleep 3" % proc)
    return got, line

def boot(env):
    vm = subprocess.Popen([VM, "run"], stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT, env=env)
    t0 = time.time()
    while time.time() - t0 < 400:
        time.sleep(10)
        rc, out = ssh(env, "ps ax | grep -c '[F]inder.app'", 20)
        if rc == 0 and out.strip() not in ("", "0"):
            break
    time.sleep(45)   # let login items settle
    return vm

def stop(vm, env):
    ssh(env, "sudo shutdown -h now", 90)
    try:
        vm.wait(timeout=150)
    except subprocess.TimeoutExpired:
        print("did not power off; killing", flush=True); vm.kill(); vm.wait()

OA_RE = XON_RE = "seconds:? [0-9.]+ fps"   # "N frames S seconds F fps ..." from both engines
CONFIGS = [("sl", {"OS": "sl"}, [("oa1024", OA % (0, 1024, 640), "openarena.ub", OA_RE), ("xonotic", XON, "xonotic-osx-sdl-bin", XON_RE)]),
           ("sl1440", {"OS": "sl", "RES": "2560x1440"}, [("oa1440", OA % (1, 2560, 1440), "openarena.ub", OA_RE)]),
           ("lion", {"OS": "lion"}, [("oa1024", OA % (0, 1024, 640), "openarena.ub", OA_RE), ("xonotic", XON, "xonotic-osx-sdl-bin", XON_RE)])]

def main():
    rounds = int(sys.argv[1])
    arms = []
    for a in sys.argv[2:]:
        name, rest = a.split("=", 1)
        lib, _, extra = rest.partition(":")
        arms.append((name, os.path.abspath(lib), dict([extra.split("=", 1)]) if extra else {}))
    only = os.environ.get("ONLY")
    out = open(os.path.join(W, "fpsab.csv"), "a")
    for r in range(1, rounds + 1):
        for cname, cenv, tests in CONFIGS:
            if only and cname not in only.split(","):
                continue
            for name, lib, extra in (arms if r % 2 else arms[::-1]):
                shutil.copyfile(lib, SNAPSO)
                env = dict(os.environ, **cenv, **extra)
                vm = boot(env)
                for tname, cmd, proc, pat in tests:
                    fps, line = timedemo(env, cmd, proc, pat, 420)
                    print(r, cname, name, tname, fps, "|", line, flush=True)
                    out.write("%d,%s,%s,%s,%s\n" % (r, cname, name, tname, fps)); out.flush()
                stop(vm, env)

main()
