#!/usr/bin/env python3
"""soak.py MINUTES : open/close GL, CL and UI apps in the running SL app VM (tests/guest-gl/vm.sh run, started with
SNOWBRIDGE_GL_DEBUG=1 SNOWBRIDGE_GL_LOG=guest/work/apps/soak-gl.log) and sample the host QEMU process after each cycle.
Writes guest/work/apps/soak.csv. Run inside nix develop."""
import collections, os, re, subprocess, sys, time
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
W = os.path.join(ROOT, "guest", "work", "apps")
sys.path.insert(0, os.path.join(ROOT, "guest", "common"))
from qmp import QMP

LOG = os.path.join(W, "soak-gl.log")

def ssh(cmd, timeout=120):
    try:
        r = subprocess.run([os.path.join(ROOT, "tests/guest-gl/vm.sh"), "ssh", cmd], capture_output=True, timeout=timeout)
        return r.returncode, (r.stdout + r.stderr).decode(errors="replace")
    except subprocess.TimeoutExpired:
        return 124, "timeout"

def qemu_pid():
    for p in os.listdir("/proc"):
        if p.isdigit():
            try:
                c = open("/proc/%s/cmdline" % p, "rb").read().split(b"\0")
            except OSError:
                continue
            if c and c[0].endswith(b"/apps/snap/qemu"):
                return int(p)
    return None

def sample(pid):
    st = dict(l.split(":", 1) for l in open("/proc/%d/status" % pid) if ":" in l)
    rss = int(st["VmRSS"].split()[0]) // 1024
    anon = int(st["RssAnon"].split()[0]) // 1024
    thr = int(st["Threads"])
    fds = len(os.listdir("/proc/%d/fd" % pid))
    smi = subprocess.run(["nvidia-smi"], capture_output=True, text=True).stdout
    m = re.search(r"\s%d\s+\S+\s+.*?(\d+)MiB \|" % pid, smi)
    log = open(LOG, errors="replace").read() if os.path.exists(LOG) else ""
    created, freed = log.count("ctx_create "), log.count("ctx_free ")
    errs = [l for l in log.split("\n") if re.search(r"failed|refus|unsupported|abort|assert|lost|GL error|out of memory", l, re.I)]
    return dict(rss_mib=rss, anon_mib=anon, threads=thr, fds=fds, vram_mib=int(m.group(1)) if m else -1,
                ctx_live=created - freed, ctx_created=created, streams_opened=log.count("guest stream opened"),
                log_kib=len(log) // 1024, errors=len(errs)), errs

def display_alive(q):
    """A Finder view toggle must reach the screen within 15 s."""
    ssh("osascript -e 'tell application \"Finder\" to activate' -e 'tell application \"Finder\" to if (count windows) is 0 then open (path to applications folder)'")
    ssh("osascript -e 'tell application \"Finder\" to set current view of front window to icon view'")   # known start state
    time.sleep(4)
    def grab():
        q.screendump(os.path.join(W, "soak.ppm"), "ppm")
        d = open(os.path.join(W, "soak.ppm"), "rb").read()
        return d[len(d) // 12:]
    for view in ("list", "icon"):
        a = grab()
        ssh("osascript -e 'tell application \"Finder\" to set current view of front window to %s view'" % view)
        t = time.time()
        while grab() == a:
            if time.time() - t > 15:
                return False
            time.sleep(0.2)
    return True

GAME = "open ~/oa/OpenArena.app --args +set r_fullscreen %d +set r_mode -1 +set r_customwidth %d +set r_customheight %d +set s_initsound 0 +set com_introPlayed 1 +devmap oa_dm1 +addbot sarge 3 +addbot grunt 3"
XON = "open ~/Xonotic/Xonotic.app --args -basedir /Users/kiloscale/Xonotic +vid_fullscreen 0 +vid_width 1024 +vid_height 640 +vid_desktopfullscreen 0 +snd_initialize 0 +skill 3 +bot_number 3 +map afterslime"
STEPS = [
    ("oa-window", GAME % (0, 1024, 640), 25, "killall -9 openarena.ub"),
    ("glprobe+cltest", "cd apps; ./glprobe >/dev/null 2>&1; ./cltest -g -q | tail -1; arch -i386 ./cltest -q | tail -1", 0, None),
    ("xonotic", XON, 40, "killall -9 xonotic-osx-sdl-bin"),
    ("ci-filters", "cd apps; python cifilters.py ci 2>/dev/null | tail -1", 0, None),
    ("apps", "open -a TextEdit; open -a Chess; open -a Safari; open -a 'System Preferences'", 12,
     "killall TextEdit Chess Safari 'System Preferences'"),
    ("flurry", "open /System/Library/Frameworks/ScreenSaver.framework/Resources/ScreenSaverEngine.app", 10, "killall ScreenSaverEngine"),
    ("oa-full", GAME % (1, 1280, 800), 20, "killall -9 openarena.ub"),
    ("dock-expose", "killall Dock", 8, None),
]

def main():
    minutes = float(sys.argv[1])
    q = QMP(os.path.join(W, "sl.qmp"))
    pid = qemu_pid()
    assert pid, "no app VM"
    ssh("defaults -currentHost write com.apple.screensaver moduleDict -dict moduleName Flurry path '/System/Library/Screen Savers/Flurry.saver' type -int 0; mkdir -p ~/apps/ci")
    out = open(os.path.join(W, "soak.csv"), "w")
    keys = None
    seen_errs = collections.Counter()
    start, cycle = time.time(), 0

    def record(step, note):
        nonlocal keys
        s, errs = sample(pid)
        for e in errs:
            seen_errs[re.sub(r"0x[0-9a-f]+|\d+", "N", e)[:160]] += 1
        if keys is None:
            keys = list(s)
            out.write("t_s,cycle,step," + ",".join(keys) + ",note\n")
        out.write("%d,%d,%s,%s,%s\n" % (time.time() - start, cycle, step, ",".join(str(s[k]) for k in keys), note.replace(",", ";")))
        out.flush()

    record("start", "")
    while time.time() - start < minutes * 60:
        cycle += 1
        for name, cmd, wait, stop in STEPS:
            rc, text = ssh(cmd, 600)
            time.sleep(wait)
            note = "rc=%d %s" % (rc, " ".join(text.split())[-90:] if name in ("glprobe+cltest", "ci-filters") or rc else "")
            if stop:
                ssh(stop + "; sleep 3")
            record(name, note)
        rc, text = ssh("ps axo pid,state,comm | egrep -i 'openarena|xonotic|ScreenSaver|TextEdit|Chess|Safari' | grep -v egrep", 60)
        record("idle", "left=%s display_alive=%s" % (" ".join(text.split()) or "none", display_alive(q)))
    q.screendump(os.path.join(W, "soak-end.png"))
    rc, text = ssh("ls -t /Library/Logs/DiagnosticReports ~/Library/Logs/DiagnosticReports 2>/dev/null | head -20; uptime")
    print(text)
    print("cycles", cycle, "distinct error lines", len(seen_errs))
    for k, v in seen_errs.most_common(10):
        print(" ", k)

if __name__ == "__main__":
    main()
