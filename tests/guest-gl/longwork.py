#!/usr/bin/env python3
"""longwork.py sl|lion [out.csv] : do long GPU operations panic or freeze an SMP=2 guest?  (acceptance for the async waits)

Run inside `nix develop` after `vm.sh snap` and `build.sh`. Boots throwaway overlays of guest/work/apps/<os>.qcow2 (never
written), runs tests/guest-gl/longwork.c for OpenCL (clFinish, clWaitForEvents) and GLSL (glFinish, glReadPixels) at
0.5/1/2/5/20 s (GL up to 2 s: see GL_MAX_SECONDS) with a second thread of the same process doing mmap/munmap/fork, reboots after a panic or hang, and checks
UI liveness during operations without that thread (CL 5 and 20 s, GL 2 s). Writes CSV (default guest/work/apps/longwork-<os>.csv)
and ends with "SUMMARY <os> pass=N fail=N skipped=N"; exit status 0 only if everything passed.
After a failure the longer durations of that operation are skipped. UI "frozen" (no screen update within 8 s) fails."""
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
# A single GLSL draw of about 4.5 s is killed by the NVIDIA driver (host kernel "Xid 109 CTX SWITCH TIMEOUT") on the GPU
# that also drives the desktop, and the guest sees no GL error: do not go there.
GL_MAX_SECONDS = 2

def ssh(cmd, timeout):
    try:
        r = subprocess.run([VM, "ssh", cmd], capture_output=True, timeout=timeout, env=ENV)
        return r.returncode, (r.stdout + r.stderr).decode(errors="replace")
    except subprocess.TimeoutExpired:
        return 124, "timeout"

class Guest:
    def __init__(self):
        self.vm = self.q = None

    def boot(self):
        self.stop()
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
        """(seconds until a Finder view toggle reaches the screen or None, seconds for an ssh command). Screen first:
        it does not depend on the guest scheduling anything for us."""
        a = self.screen()[1]; a = a[len(a) // 12:]
        self.q.press("meta_l", "2"); t = time.time(); changed = None
        while time.time() - t < 8:
            time.sleep(0.1)
            b = self.screen()[1]
            if b[len(b) // 12:] != a:
                changed = time.time() - t
                break
        t = time.time(); ssh("true", 40); sshs = time.time() - t
        self.q.press("meta_l", "1")
        return changed, sshs

def xids(since):
    """Host GPU errors since `since` (epoch seconds): a case that causes one did not really run."""
    r = subprocess.run(["journalctl", "-k", "--since", "@%d" % since, "--no-pager"], capture_output=True, text=True)
    return sum("NVRM: Xid" in l for l in r.stdout.split("\n"))

def run_one(g, op, mode, dur, stress):
    result = {}
    cmd = "/tmp/longwork %s %s %s %s 2>&1" % (op, dur, mode, "stress" if stress else "")
    th = threading.Thread(target=lambda: result.update(zip(("rc", "out", "end"), ssh(cmd, int(dur * 6 + 90)) + (time.time(),))))
    began = time.time()
    th.start()
    ssh_mid = screen_mid = ""; frozen = False; probed = None
    if not stress:
        # calibration first (a few runs of up to ~1 s), then the long operation: probe in its second quarter
        time.sleep(4 + dur * 0.3)
        if th.is_alive():
            probed = time.time()
            c, s = g.ui_probe()
            ssh_mid, screen_mid = "%.2f" % s, ("%.2f" % c) if c is not None else "none-in-8s"
            frozen = c is None or c > 3
    th.join()
    m = re.search(r"DONE .* took=([0-9.]+) s; other thread: (-?\d+) unmaps during the wait, longest stall ([0-9.]+) s", result["out"])
    if result["rc"] == 0 and m:
        if probed and result["end"] - float(m.group(1)) > probed:
            screen_mid += " (probe before the operation)"; frozen = False
        verdict = "host-xid" if xids(began) else "ui-frozen" if frozen else "ok"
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

def main():
    g = Guest()
    out = csv.writer(open(OUT, "w"), lineterminator="\n")
    out.writerow("os,api,wait,seconds,second_thread,result,took,unmaps,stall,ssh_during,screen_update_during,screenshot".split(","))
    counts = {"pass": 0, "fail": 0, "skipped": 0}
    cases = [(op, mode, d, True) for op, mode in OPS for d in DURATIONS if op != "gl" or d <= GL_MAX_SECONDS]
    cases += [(op, mode, d, False) for op, mode in OPS for d in ((5, 20) if op == "cl" else (GL_MAX_SECONDS,))]
    only = os.environ.get("ONLY")   # e.g. ONLY=gl:none
    if only:
        cases = [c for c in cases if "%s:%s" % (c[0], "stress" if c[3] else "none") in only.split(",")]
    failed = {}
    g.boot()
    for op, mode, dur, stress in cases:
        if (op, mode, stress) in failed:
            row = ["skipped (failed at %s s)" % failed[op, mode, stress], "", "", "", "", "", ""]
            counts["skipped"] += 1
        else:
            row = list(run_one(g, op, mode, dur, stress))
            if row[0] == "ok":
                counts["pass"] += 1
            else:
                counts["fail"] += 1
                failed[op, mode, stress] = dur
        line = [OSN, op, mode, dur, "stress" if stress else "none"] + row
        out.writerow(line)
        print(",".join(str(x) for x in line), flush=True)
        if row[0] in ("panic", "hang"):
            g.boot()
    g.stop()
    os.remove(DISK)
    print("SUMMARY %s pass=%d fail=%d skipped=%d" % (OSN, counts["pass"], counts["fail"], counts["skipped"]), flush=True)
    sys.exit(0 if not counts["fail"] else 1)

main()
