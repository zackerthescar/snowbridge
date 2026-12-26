#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Install VIM's PassthroughOpenGL *userland* payload into a running Snow Leopard / Lion guest over ssh.

The kernel side (VMsvga2.kext, VMsvga2Accel.kext) is NOT installed to disk: it is injected by OpenCore
(guest/mac/build-esp.py --vim), exactly as VIM does.  This script mirrors VIM's tools/opengl-install-bootstrap.m
(Installed(), lines ~479-569):

  OpenGL.framework/Versions/A/Resources/GLEngine.bundle/GLEngine                  <- payload GLEngine (replacement gli* engine)
  OpenGL.framework/Versions/A/Resources/GLEngine.bundle/libVIMPassthroughOpenGL.dylib
  OpenGL.framework/Versions/A/Resources/GLEngineStock.bundle/GLEngineStock        <- Apple's original GLEngine (software recovery)
  /System/Library/Extensions/VMsvga2GA.plugin/Contents/{Info.plist,MacOS/VMsvga2GA}
  /Library/Application Support/SnowBridge/OriginalGraphics/<build>/GLEngine       <- verified backup of Apple's engine

libVIMPassthroughOpenGL.dylib is patched on the host first (guest/toolchain/patch-gl-reentrant-lock.py: a GL call from
a signal handler no longer deadlocks the process, e.g. OpenArena on SIGTERM). The patcher only accepts the exact files
it knows; anything else installs VIM's original with a warning. --no-patch installs the original.

Idempotent (digest compares, never backs up its own engine).  `--uninstall` restores Apple's GLEngine and removes the rest.
Not installed on purpose: VIM's helper agents (opengl-guest-agent/display-agent/clipboard/...: they talk to VIM's macOS host app).

usage: install-payload.py [--os sl|lion] [--port 2299] [--uninstall] [--no-restart-hint]
"""
import argparse, hashlib, io, os, subprocess, sys, tarfile, tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
PREBUILT = os.path.join(ROOT, "third_party/vim/prebuilt/PassthroughOpenGL")
# key: $SSH_KEY, else guest/work/ssh/id_rsa here or in the checkout; without one ssh asks for the password (once)
KEY = os.environ.get("SSH_KEY") or next((k for k in (os.path.abspath("guest/work/ssh/id_rsa"),
                                                     os.path.join(ROOT, "guest/work/ssh/id_rsa")) if os.path.exists(k)), None)
USER = os.environ.get("GUEST_USER", "kiloscale")
PATCHER = os.path.join(ROOT, "guest/toolchain/patch-gl-reentrant-lock.py")
FILES = ["GLEngine", "libVIMPassthroughOpenGL.dylib", "VMsvga2GA.plugin/Contents/Info.plist",
         "VMsvga2GA.plugin/Contents/MacOS/VMsvga2GA"]


def patched_library(original, workdir):
    """Path of the reentrancy-patched copy of the client library, or `original` (with a warning) if it was refused."""
    out = os.path.join(workdir, "libVIMPassthroughOpenGL.dylib")
    r = subprocess.run([sys.executable, PATCHER, original, out], capture_output=True, text=True)
    if r.returncode:
        print("WARNING: GL library NOT patched, installing VIM's original: %s" % (r.stderr or r.stdout).strip()[-300:],
              file=sys.stderr)
        return original
    print("GL library patched: sha256 %s..." % hashlib.sha256(open(out, "rb").read()).hexdigest()[:16])
    return out


def ssh(port, cmd, stdin=None, check=True):
    argv = ["ssh", "-p", str(port), "-o", "StrictHostKeyChecking=no", "-o", "UserKnownHostsFile=/dev/null",
            "-o", "HostKeyAlgorithms=+ssh-rsa", "-o", "PubkeyAcceptedAlgorithms=+ssh-rsa",
            "-o", "KexAlgorithms=+diffie-hellman-group1-sha1,diffie-hellman-group14-sha1",
            "-o", "ControlMaster=auto", "-o", "ControlPath=/tmp/sb-ssh-%C", "-o", "ControlPersist=60",
            "-o", "ConnectTimeout=20", "-o", "LogLevel=ERROR"]
    argv += (["-i", KEY, "-o", "BatchMode=yes"] if KEY else []) + [USER + "@127.0.0.1", cmd]
    r = subprocess.run(argv, input=stdin, capture_output=True)
    out = (r.stdout + r.stderr).decode(errors="replace")
    if check and r.returncode:
        sys.exit("ssh failed (%d): %s\n%s" % (r.returncode, cmd[:200], out))
    return out


INSTALL = r"""
set -e
SB="/Library/Application Support/SnowBridge"
RES=/System/Library/Frameworks/OpenGL.framework/Versions/A/Resources
ENG=$RES/GLEngine.bundle; STOCK=$RES/GLEngineStock.bundle
GA=/System/Library/Extensions/VMsvga2GA.plugin/Contents
P=/tmp/sbpayload
BUILD=$(sw_vers -buildVersion); VER=$(sw_vers -productVersion)
dg() { openssl dgst -sha256 "$1" 2>/dev/null | sed 's/.*= //'; }
echo "guest $VER ($BUILD)"
BK="$SB/OriginalGraphics/$BUILD"
mkdir -p "$BK" && chmod 700 "$SB" "$SB/OriginalGraphics" "$BK"
CUR=$(dg $ENG/GLEngine); NEW=$(dg $P/GLEngine)
if [ "$CUR" != "$NEW" ]; then
  # current engine is Apple's (or an unknown one): keep it unless a different backup already exists
  if [ -f "$BK/GLEngine" ]; then
    [ "$(dg "$BK/GLEngine")" = "$CUR" ] || { echo "ERROR: unexpected graphics implementation occupies build $BUILD"; exit 3; }
  else cp "$ENG/GLEngine" "$BK/GLEngine"; chmod 600 "$BK/GLEngine"; fi
fi
[ -f "$BK/GLEngine" ] || { echo "ERROR: no original GLEngine backup"; exit 3; }
mkdir -p "$STOCK" "$GA/MacOS"
[ "$(dg $STOCK/GLEngineStock)" = "$(dg "$BK/GLEngine")" ] || { cp "$BK/GLEngine" $STOCK/GLEngineStock; chmod 755 $STOCK/GLEngineStock; }
for f in Info.plist; do cmp -s $P/VMsvga2GA.plugin/Contents/$f $GA/$f || cp $P/VMsvga2GA.plugin/Contents/$f $GA/$f; chmod 644 $GA/$f; done
cmp -s $P/VMsvga2GA.plugin/Contents/MacOS/VMsvga2GA $GA/MacOS/VMsvga2GA || cp $P/VMsvga2GA.plugin/Contents/MacOS/VMsvga2GA $GA/MacOS/VMsvga2GA
chmod 755 $GA/MacOS/VMsvga2GA
# dependency first, public engine last
cmp -s $P/libVIMPassthroughOpenGL.dylib $ENG/libVIMPassthroughOpenGL.dylib || cp $P/libVIMPassthroughOpenGL.dylib $ENG/libVIMPassthroughOpenGL.dylib
chmod 755 $ENG/libVIMPassthroughOpenGL.dylib
[ "$CUR" = "$NEW" ] || cp $P/GLEngine $ENG/GLEngine
chmod 755 $ENG/GLEngine
chown -R root:wheel $ENG $STOCK /System/Library/Extensions/VMsvga2GA.plugin
chmod 755 /System/Library/Extensions/VMsvga2GA.plugin /System/Library/Extensions/VMsvga2GA.plugin/Contents $GA/MacOS
[ "$(dg $ENG/GLEngine)" = "$NEW" ] && [ "$(dg $ENG/libVIMPassthroughOpenGL.dylib)" = "$(dg $P/libVIMPassthroughOpenGL.dylib)" ] || { echo "ERROR: read-back verification failed"; exit 4; }
echo "installed: engine $NEW"; echo "original: $(dg "$BK/GLEngine")"
rm -rf $P
sync
"""

UNINSTALL = r"""
set -e
SB="/Library/Application Support/SnowBridge"
RES=/System/Library/Frameworks/OpenGL.framework/Versions/A/Resources
BUILD=$(sw_vers -buildVersion); BK="$SB/OriginalGraphics/$BUILD/GLEngine"
[ -f "$BK" ] || { echo "no backup for $BUILD: nothing to restore"; exit 3; }
cp "$BK" $RES/GLEngine.bundle/GLEngine; chmod 755 $RES/GLEngine.bundle/GLEngine
rm -f $RES/GLEngine.bundle/libVIMPassthroughOpenGL.dylib
rm -rf $RES/GLEngineStock.bundle /System/Library/Extensions/VMsvga2GA.plugin
sync; echo restored
"""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--os", choices=["sl", "lion", "sierra"])
    ap.add_argument("--port", type=int, default=int(os.environ.get("SSH_PORT", "0")))
    ap.add_argument("--uninstall", action="store_true")
    ap.add_argument("--no-patch", action="store_true", help="install VIM's unpatched GL client library")
    a = ap.parse_args()
    a.port = a.port or {"lion": 2223, "sierra": 2224}.get(a.os, 2222)
    ver = ssh(a.port, "sw_vers -productVersion").strip()
    osn = a.os or ("sl" if ver.startswith("10.6") else "lion" if ver.startswith("10.7") else "sierra" if ver.startswith("10.12") else None)
    if not osn or ver.rsplit(".", ver.count(".") - 1)[0] != {"sl": "10.6", "lion": "10.7", "sierra": "10.12"}[osn]:
        sys.exit("guest is %s; payload set %s does not apply" % (ver, osn))
    if a.uninstall:
        print(ssh(a.port, "sudo -n sh -c '%s'" % UNINSTALL.replace("'", "'\\''")))
        return
    src = os.path.join(os.environ.get("VIM_UPSTREAM") or os.path.join(ROOT, "../vim-upstream/Source/prebuilt/PassthroughOpenGL"), "sierra", "GuestTools") \
        if osn == "sierra" else os.path.join(PREBUILT, {"sl": "snowleopard", "lion": "lion"}[osn], "GuestTools")
    paths = {f: os.path.join(src, f) for f in FILES}
    buf = io.BytesIO()
    with tempfile.TemporaryDirectory() as workdir:
        lib = "libVIMPassthroughOpenGL.dylib"
        if not a.no_patch:
            paths[lib] = patched_library(paths[lib], workdir)
        with tarfile.open(fileobj=buf, mode="w") as t:
            for f in FILES:
                ti = t.gettarinfo(paths[f], arcname="sbpayload/" + f)
                ti.uid = ti.gid = 0; ti.uname = ti.gname = ""
                ti.mode = 0o644 if f.endswith(".plist") else 0o755
                with open(paths[f], "rb") as fh:
                    t.addfile(ti, fh)
    ssh(a.port, "rm -rf /tmp/sbpayload; cd /tmp && tar xf -", stdin=buf.getvalue())
    print(ssh(a.port, "sudo -n sh -c '%s'" % INSTALL.replace("'", "'\\''")))
    print("reboot the guest (GLEngine is loaded by WindowServer at login).")


if __name__ == "__main__":
    main()
