#!/usr/bin/env python3
"""menubar.py BOOTS : boot the SL app VM repeatedly, screendump at 90/150/240 s after start and classify the menu bar.
Run inside nix develop, after `vm.sh snap`. Writes guest/work/apps/menubar/{bNN_TTT.png,result.csv}.
Classes: correct (light grey bar), blue (bar area strongly blue), missing (bar area looks like the wallpaper),
nodesktop (no Dock/desktop yet, e.g. still booting)."""
import os, subprocess, sys, time
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
W = os.path.join(ROOT, "guest", "work", "apps")
OUT = os.path.join(W, "menubar")
sys.path.insert(0, os.path.join(ROOT, "guest", "common"))
from qmp import QMP
VM = os.path.join(ROOT, "tests/guest-gl/vm.sh")

def classify(ppm):
    d = open(ppm, "rb").read()
    head = d.split(b"\n", 3)
    w, h = map(int, head[1].split()); px = head[3]
    def mean(y, x0, x1):
        s = [0, 0, 0]; n = 0
        for x in range(x0, x1, 3):
            i = (y * w + x) * 3
            for c in range(3): s[c] += px[i + c]
            n += 1
        return [v / n for v in s]
    # an empty stretch of the bar (middle) at two rows
    bar = [mean(y, w * 2 // 5, w * 3 // 5) for y in (5, 15)]
    r, g, b = [(bar[0][c] + bar[1][c]) / 2 for c in range(3)]
    lit = sum(px[::997]) / len(px[::997])
    if lit < 30: return "nodesktop", (r, g, b)
    if min(r, g, b) > 150 and max(r, g, b) - min(r, g, b) < 40: return "correct", (r, g, b)
    if b > r + 50 and b > 150: return "blue", (r, g, b)
    return "missing", (r, g, b)

def main():
    boots = int(sys.argv[1]); os.makedirs(OUT, exist_ok=True)
    out = open(os.path.join(OUT, "result.csv"), "a")
    for n in range(1, boots + 1):
        t0 = time.time()
        vm = subprocess.Popen([VM, "run"], stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
        row = []
        for at in (90, 150, 240):
            time.sleep(max(0, at - (time.time() - t0)))
            q = QMP(os.path.join(W, "sl.qmp"))
            ppm = os.path.join(OUT, "cur.ppm")
            q.cmd("screendump", filename=ppm, format="ppm")
            png = os.path.join(OUT, "b%02d_%d.png" % (n, at))
            q.cmd("screendump", filename=png, format="png")
            q.f.close(); q.s.close()
            row.append("%s(%d/%d/%d)" % ((classify(ppm)[0],) + tuple(int(v) for v in classify(ppm)[1])))
        print("boot", n, row, flush=True)
        out.write("%d,%s\n" % (n, ",".join(row))); out.flush()
        subprocess.run([VM, "ssh", "sudo shutdown -h now"], capture_output=True, timeout=90)
        try:
            vm.wait(timeout=120)
        except subprocess.TimeoutExpired:
            print("boot", n, "did not power off; killing", flush=True); vm.kill(); vm.wait()

main()
