#!/usr/bin/env python3
"""longwork.py sl|lion [out.csv] : do long GPU operations panic or freeze an SMP=2 guest?  (acceptance for the async waits)

Run inside `nix develop` after `vm.sh snap` and `build.sh`. Boots throwaway overlays of guest/work/apps/<os>.qcow2 (never
written) and runs tests/guest-gl/longwork.c, with a second thread of the same process doing mmap/munmap/fork, and again
without it while probing UI liveness (screen update, ssh).

Default: one trivial draw/kernel and no calibration; the long wait is an ARTIFICIAL host-side delay (SNOWBRIDGE_TEST_SLOW_FINISH_MS / _CL_MS, exact, no GPU
load), for OpenCL (clFinish, clWaitForEvents), glFinish and glReadPixels at 0.5/1/2/5/20 s; one boot per duration and API, because the delay
applies to every such call in the guest. The GL delay also holds back WindowServer, so UI liveness is judged for CL only.
(The GL no-thread rows then only show that the operation completes without a panic.) Delay mode also covers glReadPixels.
REAL=1: real GPU work instead. CL up to 20 s; GL only up to GL_MAX_SECONDS: this GPU drives the host desktop, and a
draw of ~4.5 s is killed by the driver (Xid 109) with no GL error in the guest.
In both modes the whole run stops at the first host Xid.

ONLY=cl:stress,gl:none and DUR=1,5 narrow the cases. Writes CSV (default guest/work/apps/longwork-<os>.csv), ends with
"SUMMARY <os> mode=delay|real pass=N fail=N skipped=N"; exit status 0 only if everything passed. After a failure the
longer durations of that operation are skipped. A screen update later than 3 s after input is "ui-frozen"."""
import csv, os, re, subprocess, sys, threading, time
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
W = os.path.join(ROOT, "guest", "work", "apps")
VM = os.path.join(ROOT, "tests", "guest-gl", "vm.sh")
sys.path.insert(0, os.path.join(ROOT, "guest", "common"))
from qmp import QMP

OSN = sys.argv[1]
OUT = sys.argv[2] if len(sys.argv) > 2 else os.path.join(W, "longwork-%s.csv" % OSN)
DISK = os.path.join(W, "throwaway-%s.qcow2" % OSN)
ENV = dict(os.environ, OS=OSN, SMP="2", DISK=DISK)
OPS = [("cl", "finish"), ("cl", "events"), ("gl", "finish"), ("gl", "readpixels")]
DURATIONS = [0.5, 1, 2, 5, 20]
# Longest real GLSL draw on the GPU that also drives the host desktop.
GL_MAX_SECONDS = 1
REAL = bool(os.environ.get("REAL"))

def ssh(cmd, timeout):
    try:
        r = subprocess.run([VM, "ssh", cmd], capture_output=True, timeout=timeout, env=ENV)
        return r.returncode, (r.stdout + r.stderr).decode(errors="replace")
    except subprocess.TimeoutExpired:
        return 124, "timeout"

class Guest:
    def __init__(self):
        self.vm = self.q = None

    def boot(self, delay=None, api=None):
        self.stop()
        if delay is not None:
            # only the knob of the API under test: the GL one also delays WindowServer's own flushes and readbacks
            ENV.pop("SNOWBRIDGE_TEST_SLOW_FINISH_MS", None); ENV.pop("SNOWBRIDGE_TEST_SLOW_CL_MS", None)
            ENV["SNOWBRIDGE_TEST_SLOW_CL_MS" if api == "cl" else "SNOWBRIDGE_TEST_SLOW_FINISH_MS"] = str(int(delay * 1000))
        for attempt in (1, 2, 3):
            if os.path.exists(DISK):
                os.remove(DISK)
            subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-b", os.path.join(W, OSN + ".qcow2"), "-F", "qcow2", DISK], check=True)
            self.vm = subprocess.Popen([VM, "run"], stdout=open(os.path.join(W, "longwork-vm.log"), "w"), stderr=subprocess.STDOUT, env=ENV)
            t0 = time.time()
            while time.time() - t0 < 240:
                time.sleep(8)
                if self.vm.poll() is not None:
                    sys.exit("VM exited during boot: " + open(os.path.join(W, "longwork-vm.log")).read()[-600:])
                rc, out = ssh("ps ax | grep -c '[F]inder.app'", 20)
                if rc == 0 and out.strip() not in ("", "0"):
                    time.sleep(30)
                    ssh("killall ReportPanic DiagnosticReporter 2>/dev/null; osascript -e 'tell application \"Finder\" to activate' "
                        "-e 'tell application \"Finder\" to open (path to applications folder)'", 30)
                    for _ in range(8):   # sshd can refuse connections for a while after login
                        r = subprocess.run([VM, "scp", os.path.join(W, "bin", "longwork"), "kiloscale@127.0.0.1:/tmp/longwork"], capture_output=True, env=ENV)
                        if r.returncode == 0:
                            self.q = QMP(os.path.join(W, OSN + ".qmp"))
                            self.q.cal = (1, 0, 1, 0)
                            time.sleep(3)
                            if delay is None or api == "cl":   # the GL delay hook holds the compositor back even when idle
                                idle = self.ui_probe()[0]      # the probe must work on an idle guest, or its verdicts mean nothing
                                if idle is None or idle > 2:
                                    sys.exit("UI probe fails on the idle guest (%s)" % idle)
                                print("idle UI probe: menu in %.2f s" % idle, flush=True)
                                time.sleep(2)
                            return
                        time.sleep(8)
                    print("scp failed: %s" % r.stderr.decode(errors="replace")[-200:], flush=True)
                    break
            shot = os.path.join(W, "longwork-%s-bootfail-%d.png" % (OSN, int(time.time())))
            try:
                q = QMP(os.path.join(W, OSN + ".qmp")); q.cmd("screendump", filename=shot, format="png"); q.f.close(); q.s.close()
            except Exception as e:
                shot = "no screenshot: %s" % e
            print("boot attempt %d failed after %.0f s: %s" % (attempt, time.time() - t0, shot), flush=True)
            self.stop()
        sys.exit("guest did not boot")

    def stop(self):
        if self.q:
            try:
                self.q.cmd("quit")
            except Exception:
                pass
            self.q = None
        if self.vm:
            try:
                self.vm.wait(timeout=20)
            except subprocess.TimeoutExpired:
                subprocess.run(["pkill", "-9", "-f", "file=%s" % DISK])
                self.vm.wait(timeout=30)
            self.vm = None

    def screen(self):
        p = os.path.join(W, "longwork.ppm")
        self.q.cmd("screendump", filename=p, format="ppm")
        d = open(p, "rb").read()
        head = d.split(b"\n", 3)
        return int(head[1].split()[0]), head[3]

    def panicked(self):
        """The panic text is drawn as white glyphs on solid black boxes in the top left corner."""
        w, px = self.screen()
        black = sum(px[(y * w + x) * 3:(y * w + x) * 3 + 3] == b"\0\0\0" for y in range(0, 200, 3) for x in range(0, 400, 3))
        return black > 0.25 * len(range(0, 200, 3)) * len(range(0, 400, 3))

    def ui_probe(self):
        """(seconds until a click on the Apple menu shows a menu or None, seconds for an ssh command). Independent of which
        window has focus. Screen first: it does not depend on the guest scheduling anything for us."""
        def menu_area():
            w, px = self.screen()
            return b"".join(px[(y * w + 10) * 3:(y * w + 200) * 3] for y in range(30, 200, 2))
        a = menu_area()
        self.q.click(20, 10, w=1280, h=800); t = time.time(); changed = None
        while time.time() - t < 8:
            time.sleep(0.1)
            if menu_area() != a:
                changed = time.time() - t
                break
        t = time.time(); ssh("true", 40); sshs = time.time() - t
        self.q.press("esc")
        return changed, sshs

def xids(since):
    """Host GPU errors since `since` (epoch seconds): a case that causes one did not really run."""
    r = subprocess.run(["journalctl", "-k", "--since", "@%d" % since, "--no-pager"], capture_output=True, text=True)
    return sum("NVRM: Xid" in l for l in r.stdout.split("\n"))

def run_one(g, op, mode, dur, stress):
    result = {}
    cmd = "/tmp/longwork %s %s %s %s %s 2>&1" % (op, dur, mode, "stress" if stress else "none", "" if REAL else "delay")
    th = threading.Thread(target=lambda: result.update(zip(("rc", "out", "end"), ssh(cmd, int(dur * 6 + 90)) + (time.time(),))))
    began = time.time()
    th.start()
    ssh_mid = screen_mid = ""; frozen = False; probed = None
    if not stress and op == "gl" and not REAL:
        screen_mid = "not-measurable"   # the GL delay also holds back the compositor and the test's own setup calls
    elif not stress:
        # calibration first (a few runs of up to ~1 s), then the long operation: probe in its second quarter
        time.sleep((4 if REAL else 1.5) + dur * 0.3)
        if th.is_alive():
            probed = time.time()
            c, s = g.ui_probe()
            ssh_mid, screen_mid = "%.2f" % s, ("%.2f" % c) if c is not None else "none-in-8s"
            frozen = c is None or c > 3
            if c is None:
                g.q.cmd("screendump", filename=os.path.join(W, "longwork-%s-%s-%s-%s-ui.png" % (OSN, op, mode, dur)), format="png")
    th.join()
    m = re.search(r"DONE .* took=([0-9.]+) s; other thread: (-?\d+) unmaps during the wait, longest stall ([0-9.]+) s", result["out"])
    if result["rc"] == 0 and m:
        # the operation ran in [end - took, end] (the ssh teardown after it only makes this window later, not earlier)
        missed = not stress and screen_mid != "not-measurable" and (not probed or probed < result["end"] - float(m.group(1)) - 0.3 or probed > result["end"] - 0.3)
        verdict = "ui-frozen" if frozen else "error: UI probe missed the operation" if missed else "ok"
        if not REAL and float(m.group(1)) < 0.9 * dur:
            verdict = "error: delay hook not effective (waited %s s)" % m.group(1)
        return verdict, m.group(1), m.group(2), m.group(3), ssh_mid, screen_mid, ""
    time.sleep(5)
    shot = os.path.join(W, "longwork-%s-%s-%s-%s.png" % (OSN, op, mode, dur))
    g.q.cmd("screendump", filename=shot, format="png")
    if g.panicked():
        verdict = "panic"
    elif ssh("true", 30)[0] != 0:
        verdict = "hang"
    else:
        verdict = "error: " + " ".join(result["out"].split())[-120:].replace(",", ";")
    return verdict, "", "", "", ssh_mid, screen_mid, shot

def cases():
    """(api, wait, seconds, second thread) ordered by duration, so that delay mode boots once per duration."""
    out = []
    for op, mode in OPS:
        cap = GL_MAX_SECONDS if REAL and op == "gl" else DURATIONS[-1]
        out += [(op, mode, d, True) for d in DURATIONS if d <= cap]
        out += [(op, mode, d, False) for d in ([x for x in (5, 20) if x <= cap] or [cap])]
    only = os.environ.get("ONLY")   # e.g. ONLY=gl:none
    if only:
        out = [c for c in out if "%s:%s" % (c[0], "stress" if c[3] else "none") in only.split(",")]
    if os.environ.get("DUR"):
        out = [c for c in out if str(c[2]) in os.environ["DUR"].split(",")]
    return sorted(out, key=lambda c: (c[2], c[0], not c[3]))

def main():
    g = Guest()
    out = csv.writer(open(OUT, "w"), lineterminator="\n")
    out.writerow("os,api,wait,seconds,second_thread,result,took,unmaps,stall,ssh_during,screen_update_during,screenshot".split(","))
    counts = {"pass": 0, "fail": 0, "skipped": 0}
    failed = {}
    booted = None   # delay mode: the duration the running guest was booted with
    for op, mode, dur, stress in cases():
        xid = False
        if (op, mode, stress) in failed:
            row = ["skipped (failed at %s s)" % failed[op, mode, stress], "", "", "", "", "", ""]
            counts["skipped"] += 1
        else:
            if g.vm is None or (not REAL and booted != (dur, op)):
                g.boot(None if REAL else dur, op)
                booted = (dur, op)
            began = time.time()
            row = list(run_one(g, op, mode, dur, stress))
            xid = xids(began) > 0
            if xid:
                row[0] = "host-xid"
            if row[0] == "ok":
                counts["pass"] += 1
            else:
                counts["fail"] += 1
                failed[op, mode, stress] = dur
        line = [OSN, op, mode, dur, "stress" if stress else "none"] + row
        out.writerow(line)
        print(",".join(str(x) for x in line), flush=True)
        if xid:
            print("STOP: the host GPU reported an Xid; see journalctl -k -g Xid", flush=True)
            break
        if row[0] in ("panic", "hang"):
            g.stop()
    g.stop()
    if os.path.exists(DISK):
        os.remove(DISK)
    print("SUMMARY %s mode=%s pass=%d fail=%d skipped=%d" % (OSN, "real" if REAL else "delay", counts["pass"], counts["fail"], counts["skipped"]), flush=True)
    sys.exit(0 if not counts["fail"] else 1)

main()
