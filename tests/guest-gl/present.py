#!/usr/bin/env python3
"""present.py sl|lion [out.json] : how many frames REACH THE SCANOUT, how late, and torn or dropped.

Needs a QEMU that calls sb-present-probe.h after publishing each rectangle, and the app VM booted with
SNOWBRIDGE_PRESENT_PROBE=guest/work/apps/present-<os>.log (vm.sh passes the environment on).  Run inside nix develop.
`present.py selftest` checks the analysis without a VM.

Frames of framemark.m carry their number as a bar code; the guest sends that number over UDP just before each swap, so
latency is "swap submitted -> first published rectangle showing it", both timed by the host's CLOCK_MONOTONIC.
Games and window drags carry no code: there, displayed frames are changes of the probe's whole-screen hash.
Not included: the host UI's own refresh of the console surface (QEMU's gtk/vnc timers come after this point)."""
import json, os, socket, subprocess, sys, threading, time
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
W = os.path.join(ROOT, "guest", "work", "apps")
PORT = 45123
CELL = 8

def pct(v, q):
    v = sorted(v)
    return v[min(len(v) - 1, int(q * len(v)))] if v else None

def parse(lines):
    """[(t_ns, code_top, code_bottom, hash)] from probe lines"""
    out = []
    for l in lines:
        f = l.split()
        if len(f) == 8:
            out.append((int(f[0]), int(f[5]), int(f[6]), f[7]))
    return out

def analyse_codes(samples, sent, settle_ns=300_000_000):
    """samples from parse(); sent = {frame: arrival_ns}.  The last `settle_ns` of submissions are not counted: they may
    not have had time to appear."""
    if not sent:
        return {"error": "the guest sent no frames"}
    first, last = min(sent.values()), max(sent.values())
    counted = {n for n, t in sent.items() if t <= last - settle_ns} or set(sent)
    span = (max(sent[n] for n in counted) - first) / 1e9 or 1e-9
    seen, prev, torn, back, repeat, coded = {}, None, 0, 0, 0, 0
    for t, top, bottom, _ in samples:
        if t < first or top < 0:
            continue
        coded += 1
        if bottom >= 0 and bottom != top:
            torn += 1
        if prev is not None:
            back += top < prev
            repeat += top == prev
        prev = top
        for n in (top, bottom):
            if n >= 0 and n in sent and n not in seen:
                seen[n] = t
    shown = counted & set(seen)
    lat = [(seen[n] - sent[n]) / 1e6 for n in shown]
    updates = sum(1 for t, *_ in samples if first <= t <= last)
    return {"rendered_fps": round(len(counted) / span, 1), "displayed_fps": round(len(shown) / span, 1),
            "frames": len(counted), "never_displayed_pct": round(100 * (1 - len(shown) / len(counted)), 1),
            "updates_per_s": round(updates / ((last - first) / 1e9 or 1e-9), 1), "updates_without_new_frame": repeat,
            "torn_updates_pct": round(100 * torn / coded, 1) if coded else None, "backwards": back,
            "latency_ms_p50": pct(lat, 0.5) and round(pct(lat, 0.5), 1), "latency_ms_p95": pct(lat, 0.95) and round(pct(lat, 0.95), 1),
            "latency_ms_max": round(max(lat), 1) if lat else None}

def analyse_changes(samples, t0, t1):
    """distinct published pictures per second in [t0, t1] (ns)"""
    prev, changes, updates = None, 0, 0
    for t, _, _, h in samples:
        if t0 <= t <= t1:
            updates += 1
            changes += prev is not None and h != prev
        if t <= t1:
            prev = h
    span = (t1 - t0) / 1e9 or 1e-9
    return {"displayed_changes_per_s": round(changes / span, 1), "updates_per_s": round(updates / span, 1), "seconds": round(span, 1)}

class Meter:
    def __init__(self, osn):
        self.osn = osn
        self.log = os.path.join(W, "present-%s.log" % osn)
        self.env = dict(os.environ, OS=osn)
        self.sent = {}
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(("127.0.0.1", PORT))     # the guest reaches this as 10.0.2.2
        threading.Thread(target=self._receive, daemon=True).start()

    def _receive(self):
        while True:
            d = self.sock.recv(64)
            t = time.monotonic_ns()
            if len(d) == 8 and d[:4] == b"SBFP":
                self.sent.setdefault(int.from_bytes(d[4:], "big"), t)

    def ssh(self, cmd, timeout=120):
        r = subprocess.run([os.path.join(ROOT, "tests/guest-gl/vm.sh"), "ssh", cmd], capture_output=True, timeout=timeout, env=self.env)
        return r.stdout.decode(errors="replace")

    def configure(self, x=-1, y0=0, y1=0):
        with open(self.log + ".conf", "w") as f:
            f.write("%d %d %d %d\n" % (x, y0, y1, CELL))
        time.sleep(0.3)

    def mark(self):
        return os.path.getsize(self.log) if os.path.exists(self.log) else 0

    def since(self, offset):
        time.sleep(0.5)     # the probe flushes every 100 ms
        with open(self.log) as f:
            f.seek(offset)
            return parse(f.read().split("\n"))

    def framemark(self, mode, width, height, vsync, seconds=10, arch="x86_64"):
        full = mode == "full"
        self.configure(0 if full else 64, 0 if full else 64, (height if full else 64 + height) - CELL)
        self.sent.clear()
        at = self.mark()
        out = self.ssh("id >/dev/null; arch -%s /tmp/framemark %s %d %d 10.0.2.2 %d 2>&1 | grep -v PyObj" %
                       (arch, "full" if full else "window %d %d" % (width, height), vsync, seconds, PORT), seconds + 60)
        r = analyse_codes(self.since(at), dict(self.sent))
        r["guest"] = " | ".join(l for l in out.split("\n") if l.startswith(("framemark", "DONE")))
        return r

    def changes(self, action):
        """run action() (returns extra info) and count distinct published pictures while it ran"""
        self.configure()
        at = self.mark()
        t0 = time.monotonic_ns()
        extra = action()
        t1 = time.monotonic_ns()
        r = analyse_changes(self.since(at), t0, t1)
        r.update(extra or {})
        return r

OALOG = '"$HOME/Library/Application Support/OpenArena/baseoa/qconsole.log"'

def drag(m, width, height, seconds=10, rate=60):
    """drag a Finder window in a circle at `rate` pointer moves per second"""
    sys.path.insert(0, os.path.join(ROOT, "guest", "common"))
    from qmp import QMP
    import math
    m.ssh("osascript -e 'tell application \"Finder\" to activate' -e 'tell application \"Finder\" to open (path to applications folder)' "
          "-e 'tell application \"Finder\" to set bounds of front window to {100, 100, 740, 500}'")
    time.sleep(3)
    q = QMP(os.path.join(W, m.osn + ".qmp")); q.cal = (1, 0, 1, 0)
    move = lambda x, y: q.move(x, y, w=width, h=height)
    button = lambda down: q.cmd("input-send-event", events=[{"type": "btn", "data": {"down": down, "button": "left"}}])
    def circle():
        move(420, 88); time.sleep(0.2); button(True)
        t0 = time.time(); n = 0
        while time.time() - t0 < seconds:
            n += 1
            a = n / rate * 2 * math.pi / 2.0
            move(420 + 150 * math.sin(a), 88 + 100 * (1 - math.cos(a)))
            time.sleep(max(0, t0 + n / rate - time.time()))
        button(False)
        return {"pointer_moves_per_s": round(n / (time.time() - t0), 1)}
    r = m.changes(circle)
    q.f.close(); q.s.close()
    return r

def game(m, name, width, height, full):
    """displayed pictures per second while an engine timedemo runs, next to the engine's own average frame rate"""
    if name == "openarena":
        m.ssh("killall -9 openarena.ub 2>/dev/null; rm -f %s; open ~/oa/OpenArena.app --args +set r_fullscreen %d +set r_mode -1 "
              "+set r_customwidth %d +set r_customheight %d +set s_initsound 0 +set com_introPlayed 1 +set com_maxfps 1000 "
              "+set r_swapInterval 0 +set logfile 2 +set nextdemo quit +demo demo088-test1 +timedemo 1" % (OALOG, full, width, height))
        warm, window, log, proc = 15, 60, OALOG, "openarena.ub"
    else:
        m.ssh("killall -9 xonotic-osx-sdl-bin 2>/dev/null; sudo sh -c ': > /var/log/system.log'; sudo killall -HUP syslogd; "
              "open ~/Xonotic/Xonotic.app --args -basedir /Users/kiloscale/Xonotic +vid_fullscreen %d +vid_width %d +vid_height %d "
              "+vid_desktopfullscreen 0 +vid_vsync 0 +snd_initialize 0 -benchmark demos/the-big-keybench" % (full, width, height))
        warm, window, log, proc = 12, 20, "/var/log/system.log", "xonotic-osx-sdl-bin"
    time.sleep(warm)
    r = m.changes(lambda: time.sleep(window))
    for _ in range(60):
        line = m.ssh("grep -hE 'seconds:? [0-9.]+ fps' %s | tail -1" % log).strip()
        if line:
            r["engine_result"] = line.split("]: ", 1)[-1][:90]
            break
        time.sleep(5)
    m.ssh("killall -9 %s" % proc)
    return r

def selftest():
    ms = 1_000_000
    sent = {n: n * 10 * ms for n in range(1, 101)}                  # 100 frames/s submitted
    samples = [(n * 10 * ms + 4 * ms, n, n, "h%d" % n) for n in range(1, 101, 2)]   # every other one shown, 4 ms later
    samples.append((200 * ms + 6 * ms, 20, 19, "x"))                 # one torn update
    samples.sort()
    r = analyse_codes(samples, sent, settle_ns=0)
    assert r["frames"] == 100 and abs(r["rendered_fps"] - 101) < 2 and abs(r["displayed_fps"] - 52) < 2, r
    assert r["latency_ms_p50"] == 4.0 and r["torn_updates_pct"] > 0 and r["backwards"] == 0, r
    c = analyse_changes([(i * ms, -1, -1, str(i // 20)) for i in range(1000)], 0, 999 * ms)
    assert 48 <= c["displayed_changes_per_s"] <= 50 and c["updates_per_s"] > 900, c
    print("selftest ok:", r, c)

def main():
    # CASES=framemark,drag,games (default all)
    if sys.argv[1] == "selftest":
        return selftest()
    osn = sys.argv[1]
    out = sys.argv[2] if len(sys.argv) > 2 else os.path.join(W, "present-%s.json" % osn)
    m = Meter(osn)
    if not os.path.exists(m.log):
        sys.exit("no probe log %s: boot the VM with SNOWBRIDGE_PRESENT_PROBE set, on a QEMU that has the probe" % m.log)
    subprocess.run([os.path.join(ROOT, "tests/guest-gl/vm.sh"), "scp", os.path.join(W, "bin", "framemark"),
                    "kiloscale@127.0.0.1:/tmp/framemark"], check=True, env=m.env)
    res = {}
    res_name = os.environ.get("RES", "1280x800")
    cases = [("window 1024x640", "window", 1024, 640)] if res_name == "1280x800" else []
    sw, sh = map(int, res_name.split("x"))
    cases.append(("full %s" % res_name, "full", sw, sh))
    todo = os.environ.get("CASES", "framemark,drag,games").split(",")
    for name, mode, w, h in cases if "framemark" in todo else []:
        for vsync in (0, 1):
            for arch in ("x86_64", "i386"):
                key = "%s vsync=%d %s" % (name, vsync, arch)
                res[key] = m.framemark(mode, w, h, vsync, arch=arch)
                print(key, json.dumps(res[key]), flush=True)
    if "drag" in todo:
        res["drag a Finder window"] = drag(m, sw, sh)
        print("drag", json.dumps(res["drag a Finder window"]), flush=True)
    games = [("openarena", 1024, 640, 0), ("xonotic", 1024, 640, 0)] if res_name == "1280x800" else []
    games += [("openarena", sw, sh, 1), ("xonotic", sw, sh, 1)]
    for name, w, h, full in games if "games" in todo else []:
        key = "%s %dx%d %s" % (name, w, h, "full" if full else "window")
        res[key] = game(m, name, w, h, full)
        print(key, json.dumps(res[key]), flush=True)
    with open(out, "w") as f:
        json.dump(res, f, indent=1)

if __name__ == "__main__":
    main()
