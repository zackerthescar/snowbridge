#!/usr/bin/env python3
"""fpsab.py ROUNDS NAME=LIB[:ENV=V] ... : A/B game frame rates of executor builds with engine timedemos (same camera every run).
Each (round, arm, config) is one boot of the app VM with LIB copied over guest/work/apps/snap/libsnowbridge-host.so;
arm order alternates between rounds. Configs: sl (OpenArena window + Xonotic), sl1440 (OpenArena full screen), lion.
Run inside nix develop after `vm.sh snap`. Appends to guest/work/apps/fpsab.csv."""
import os, re, shutil, subprocess, sys, time
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
W = os.path.join(ROOT, "guest", "work", "apps")
VM = os.path.join(ROOT, "tests/guest-gl/vm.sh")
sys.path.insert(0, os.path.join(ROOT, "guest", "common"))
from qmp import QMP
SNAPSO = os.path.join(W, "snap", "libsnowbridge-host.so")

def ssh(env, cmd, timeout=60):
    try:
        r = subprocess.run([VM, "ssh", cmd], capture_output=True, timeout=timeout, env=env)
        return r.returncode, r.stdout.decode(errors="replace")
    except subprocess.TimeoutExpired:
        return 124, ""

OA = ("open ~/oa/OpenArena.app --args +set r_fullscreen %d +set r_mode -1 +set r_customwidth %d +set r_customheight %d "
      "+set s_initsound 0 +set com_introPlayed 1 +set com_maxfps 1000 +set r_swapInterval 0 +set logfile 2 +set nextdemo quit +demo demo088-test1 +timedemo 1")
XON = ("open ~/Xonotic/Xonotic.app --args -basedir /Users/kiloscale/Xonotic +vid_fullscreen 0 +vid_width 1024 +vid_height 640 "
       "+vid_desktopfullscreen 0 +vid_vsync 0 +snd_initialize 0 -benchmark demos/the-big-keybench")

def timedemo(env, cmd, proc, pattern, log, limit):
    """Start the game, wait for its result line in system.log, kill it. Returns (fps or None, the line)."""
    # A game already running (Lion's Resume relaunches what was open) would ignore these arguments and steal time.
    rc, out = ssh(env, "ps ax -o command | egrep -c '[x]onotic-osx|[o]penarena[.]ub'")
    if out.strip() not in ("", "0"):
        print("WARNING: killing a game that was already running", flush=True)
        ssh(env, "killall -9 xonotic-osx-sdl-bin openarena.ub; sleep 5")
    ssh(env, "sudo sh -c ': > /var/log/system.log'; sudo killall -HUP syslogd; rm -f " + OALOG + "; " + cmd)
    t0 = time.time(); got = None; line = ""
    while time.time() - t0 < limit:
        time.sleep(10)
        rc, out = ssh(env, "grep -hE '%s' %s | tail -1" % (pattern, log))
        m = re.search(pattern.replace("[0-9.]+", "([0-9.]+)", 1), out)
        if m:
            got, line = float(m.group(1)), out.strip().split("]: ", 1)[-1][:160]; break
    ssh(env, "killall -9 %s; sleep 3" % proc)
    return got, line

def boot(env, tag):
    """Boot and wait for the Finder. A guest that never comes up (e.g. a kernel panic) is screenshot, killed and retried."""
    for attempt in (1, 2, 3):
        vm = subprocess.Popen([VM, "run"], stdout=open(os.path.join(W, "fpsab-vm.log"), "w"), stderr=subprocess.STDOUT, env=env)
        t0 = time.time()
        while time.time() - t0 < 240:
            time.sleep(10)
            if vm.poll() is not None:
                sys.exit("VM exited during boot: " + open(os.path.join(W, "fpsab-vm.log")).read()[-600:])
            rc, out = ssh(env, "ps ax | grep -c '[F]inder.app'", 20)
            if rc == 0 and out.strip() not in ("", "0"):
                time.sleep(45)   # let login items settle
                # a leftover "shut down because of a problem" dialog would sit over the game
                ssh(env, "sudo rm -f /Library/Logs/DiagnosticReports/*.panic; killall ReportPanic DiagnosticReporter 2>/dev/null")
                return vm
        shot = os.path.join(W, "fpsab-bootfail-%s-%d.png" % (tag, int(time.time())))
        try:
            q = QMP(os.path.join(W, env["OS"] + ".qmp")); q.cmd("screendump", filename=shot, format="png"); q.f.close(); q.s.close()
        except Exception as e:
            shot = "screendump failed: %s" % e
        print("BOOT FAILED", tag, "attempt", attempt, shot, flush=True)
        vm.terminate()
        subprocess.run(["pkill", "-9", "-f", "guest/work/apps/snap/qemu"])
        vm.wait(timeout=60)
    sys.exit("guest did not boot in 3 attempts: " + tag)

def stop(vm, env):
    ssh(env, "sudo shutdown -h now", 90)
    try:
        vm.wait(timeout=150)
    except subprocess.TimeoutExpired:
        print("did not power off; killing", flush=True); vm.kill(); vm.wait()

OALOG = '"$HOME/Library/Application Support/OpenArena/baseoa/qconsole.log"'
OA_RE = XON_RE = "seconds:? [0-9.]+ fps"   # "N frames S seconds F fps ..." from both engines
CONFIGS = [("sl", {"OS": "sl"}, [("oa1024", OA % (0, 1024, 640), "openarena.ub", OA_RE, OALOG), ("xonotic", XON, "xonotic-osx-sdl-bin", XON_RE, "/var/log/system.log")]),
           ("sl1440", {"OS": "sl", "RES": "2560x1440"}, [("oa1440", OA % (1, 2560, 1440), "openarena.ub", OA_RE, OALOG)]),
           ("lion", {"OS": "lion"}, [("oa1024", OA % (0, 1024, 640), "openarena.ub", OA_RE, OALOG), ("xonotic", XON, "xonotic-osx-sdl-bin", XON_RE, "/var/log/system.log")])]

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
                vm = boot(env, "%d-%s-%s" % (r, cname, name))
                for tname, cmd, proc, pat, log in tests:
                    if tname.startswith("oa") and extra.get("OA_EXTRA"): cmd = cmd + " " + extra["OA_EXTRA"]      # e.g. OA_EXTRA='+set r_primitives 2' (control arm)
                    t1 = time.time(); fps, line = timedemo(env, cmd, proc, pat, log, 600); line += " (%.0f s)" % (time.time() - t1)
                    print(r, cname, name, tname, fps, "|", line, flush=True)
                    out.write("%d,%s,%s,%s,%s\n" % (r, cname, name, tname, fps)); out.flush()
                stop(vm, env)

main()
