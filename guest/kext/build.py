#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Cross-build VMsvga2Accel.kext (x86_64) from the vendored source on Linux.

Follows third_party/vim/scripts/build-opengl-kernel.py (same Xcode source phase, preprocessor definitions and compiler
flags), but with clang + Apple ld64 + the 10.6 SDK from guest/toolchain/build.sh instead of a Mac (no plutil: the
old-style project plist is parsed here; libcc_kext is not available and not needed for x86_64).

usage (inside `nix develop`, after guest/toolchain/build.sh):  guest/kext/build.py [--os sl|lion|both] [--out DIR]
Output (default guest/work/kext/): <snowleopard|lion>/Kernel/VMsvga2Accel.kext + BuildReceipt.plist with source hashes.
"""
import argparse, hashlib, os, plistlib, re, shlex, shutil, subprocess, sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
VENDORED = SRC = os.path.join(ROOT, "third_party/vim/vendor/source/VMsvga2")
PATCHES = [os.path.join(ROOT, "guest/kext", p) for p in ("zero-on-alloc.patch", "async-wait.patch")]
TC = os.environ.get("SB_TOOLCHAIN") or os.path.join(ROOT, ".build/toolchain")
SDK = os.path.join(TC, "sdk/MacOSX10.6.sdk")
LD = os.path.join(TC, "build/ld64/src/ld/ld")
TARGET = "VMsvga2Accel"


def parse_pbx(text):
    """Old-style (NeXT) property list -> python."""
    tokens = re.findall(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"|[{}()=;,]|[^\s{}()=;,"]+', text, re.S)
    tokens = [t for t in tokens if not t.startswith("/*") and not t.startswith("//")]
    pos = 0
    def value():
        nonlocal pos
        t = tokens[pos]; pos += 1
        if t == "{":
            d = {}
            while tokens[pos] != "}":
                k = value(); assert tokens[pos] == "="; pos += 1
                d[k] = value(); assert tokens[pos] == ";"; pos += 1
            pos += 1
            return d
        if t == "(":
            l = []
            while tokens[pos] != ")":
                l.append(value())
                if tokens[pos] == ",": pos += 1
            pos += 1
            return l
        if t.startswith('"'):
            return t[1:-1].encode().decode("unicode_escape")
        return t
    return value()


def run(cmd):
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        sys.exit("FAILED: %s\n%s" % (shlex.join(cmd), r.stderr[-6000:]))
    return r.stderr


def build(osname, out, pristine):
    global SRC
    SRC = VENDORED
    if not pristine:
        # third_party stays untouched: patch a copy
        tree = os.path.join(out, "src")
        SRC = os.path.join(tree, "vendor/source/VMsvga2")      # same depth as in VIM: sources include ../../probes/
        shutil.rmtree(tree, ignore_errors=True)
        shutil.copytree(VENDORED, SRC)
        os.symlink(os.path.join(ROOT, "third_party/vim/probes"), os.path.join(tree, "probes"))
        for patch in PATCHES:
            subprocess.run(["patch", "-p1", "--no-backup-if-mismatch", "-d", SRC, "-i", patch], check=True,
                           stdout=subprocess.DEVNULL)
    objects = parse_pbx(open(os.path.join(SRC, "VMsvga2.xcodeproj/project.pbxproj")).read().split("\n", 1)[1])["objects"]
    parents = {c: k for k, v in objects.items() if v.get("isa") == "PBXGroup" for c in v.get("children", [])}
    def path(key):
        item = objects[key]
        return os.path.join(path(parents[key]) if key in parents else SRC, item.get("path", ""))
    target = next(v for v in objects.values() if v.get("isa") == "PBXNativeTarget" and v["name"] == TARGET)
    configs = objects[target["buildConfigurationList"]]["buildConfigurations"]
    config = next(objects[k]["buildSettings"] for k in configs if objects[k]["name"] == "ReleaseSnowLeo")
    version = {"snowleopard": "10.6", "lion": "10.7"}[osname]
    kernel = os.path.join(SDK, "System/Library/Frameworks/Kernel.framework")
    clang = ["clang", "-target", "x86_64-apple-macosx" + version, "-isysroot", SDK]
    flags = ["-nostdinc", "-fno-builtin", "-fno-exceptions", "-fno-rtti", "-msoft-float", "-Os", "-fno-common",
             "-mkernel", "-fapple-kext",
             # XNU has no __cxa_atexit: static destructors go to __mod_term_func, as Apple's kext compiler did
             "-fno-use-cxa-atexit", "-fno-register-global-dtors-with-atexit", "-mllvm", "-disable-atexit-based-global-dtor-lowering", "-femit-dwarf-unwind=no-compact-unwind", "-fno-unwind-tables", "-fno-asynchronous-unwind-tables", "-fasm-blocks", "-fstrict-aliasing", "-mmacosx-version-min=" + version,
             "-DKERNEL", "-DKERNEL_PRIVATE", "-DDRIVER_PRIVATE", "-DAPPLE", "-DNeXT", "-D__STDC_CONSTANT_MACROS"]
    flags += ["-D" + d for d in config["GCC_PREPROCESSOR_DEFINITIONS"]]
    for d in (kernel + "/PrivateHeaders", kernel + "/Headers", SRC + "/FB", SRC + "/AC", SRC + "/AC/UC",
              SRC + "/vmutil", SRC + "/vminclude"):
        if os.path.isdir(d):
            flags += ["-I", d]
    base = os.path.join(out, osname, "Kernel")
    work = os.path.join(out, "obj", osname)
    shutil.rmtree(os.path.join(out, osname), ignore_errors=True)
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    # the vendored tree was developed on a case-insensitive disk ("Vlog.h" is VLog.h): forwarding headers, no edits
    shim = os.path.join(work, "case-shim"); os.makedirs(shim)
    real = {f.lower(): os.path.join(d, f) for d, _, fs in os.walk(SRC) for f in fs if f.endswith(".h")}
    names = {os.path.basename(p) for p in real.values()}
    for d, _, fs in os.walk(SRC):
        for f in fs:
            for inc in re.findall(r'#\s*include\s+"([^"/]+)"', open(os.path.join(d, f), errors="replace").read()):
                if inc not in names and inc.lower() in real:
                    open(os.path.join(shim, inc), "w").write('#include "%s"\n' % real[inc.lower()])
    flags += ["-I", shim]
    inputs, sources = [], []
    for phase in target["buildPhases"]:
        phase = objects[phase]
        if phase["isa"] != "PBXSourcesBuildPhase":
            continue
        for key in phase["files"]:
            entry = objects[key]
            unit = path(entry["fileRef"])
            obj = os.path.join(work, os.path.splitext(os.path.basename(unit))[0] + ".o")
            extra = shlex.split(entry.get("settings", {}).get("COMPILER_FLAGS", ""))
            std = ["-std=gnu++98"] if unit.endswith((".cpp", ".mm")) else ["-std=gnu99"]   # period Xcode defaults
            run(clang + flags + std + extra + ["-c", unit, "-o", obj])
            inputs.append(obj); sources.append(unit)
    identifier = config["MODULE_NAME"]
    # visible in kextstat, so a guest shows which build it loaded: VIM's prebuilt 1.2.5, ours 1.2.6 pristine / 1.2.7 patched
    module_version = config.get("CURRENT_PROJECT_VERSION", "1.2.5")
    # visible in kextstat, so a guest shows which build it loaded: VIM's prebuilt 1.2.5, ours 1.2.6 pristine / 1.2.8
    # patched.  Only the bundle's own version: the same variable also names the required VMsvga2 version.
    bundle_version = "1.2.6" if pristine else "1.2.8"
    module = os.path.join(work, "module.c")
    open(module, "w").write(
        "#include <mach/kmod.h>\nextern kern_return_t _start(kmod_info_t *,void *);\n"
        "extern kern_return_t _stop(kmod_info_t *,void *);\n"
        'KMOD_EXPLICIT_DECL(%s,"%s",_start,_stop)\n' % (identifier, module_version) +
        "__private_extern__ kmod_start_func_t *_realmain = 0;\n__private_extern__ kmod_stop_func_t *_antimain = 0;\n"
        "__private_extern__ int _kext_apple_cc = __APPLE_CC__;\n")
    meta = os.path.join(work, "module.o")
    run(clang + flags + ["-D__APPLE_CC__=5666", "-c", module, "-o", meta])
    bundle = os.path.join(base, TARGET + ".kext", "Contents")
    os.makedirs(os.path.join(bundle, "MacOS"))
    exe = os.path.join(bundle, "MacOS", TARGET)
    run(clang + ["-mmacosx-version-min=" + version, "--ld-path=" + LD, "-mlinker-version=253", "-nostdlib",
                 "-Xlinker", "-kext", *inputs, "-L" + SDK + "/usr/lib", "-lkmodc++", meta, "-lkmod", "-o", exe])
    text = open(os.path.join(SRC, config["INFOPLIST_FILE"])).read()
    subs = {"EXECUTABLE_NAME": TARGET, "PRODUCT_NAME": TARGET, "MODULE_NAME": identifier,
            "MODULE_VERSION": module_version, "DYLIB_COMPATIBILITY_VERSION": module_version,
            "PRODUCT_BUNDLE_IDENTIFIER": identifier, "MARKETING_VERSION": module_version,
            "CURRENT_PROJECT_VERSION": module_version, "COPYRIGHT_NOTICE": "Copyright 2009-2013 Zenith432"}
    for k, v in subs.items():
        text = text.replace("${%s}" % k, v).replace("$(%s)" % k, v)
    assert "${" not in text and "$(" not in text, "unexpanded kext metadata"
    info = plistlib.loads(text.encode())
    info["CFBundleVersion"] = bundle_version
    open(os.path.join(bundle, "Info.plist"), "wb").write(plistlib.dumps(info))
    digest = lambda p: hashlib.sha256(open(p, "rb").read()).hexdigest()
    receipt = {"FormatVersion": 1, "SDKVersion": "10.6", "DeploymentTarget": version, "KernelArchitecture": "x86_64",
               "Builder": "guest/kext/build.py (SnowBridge)",
               "Compiler": subprocess.check_output(["clang", "--version"], text=True).splitlines()[0],
               "Sources": {os.path.relpath(p, ROOT): digest(p) for p in sorted(
                   os.path.join(d, f) for d, _, fs in os.walk(VENDORED) for f in fs)},
               "Patches": {} if pristine else {os.path.relpath(p, ROOT): digest(p) for p in PATCHES},
               "Files": {TARGET + ".kext/Contents/MacOS/" + TARGET: digest(exe)}}
    open(os.path.join(base, "BuildReceipt.plist"), "wb").write(plistlib.dumps(receipt))
    print("built", exe)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--os", choices=["sl", "lion", "both"], default="both")
    ap.add_argument("--out", default=os.path.join(ROOT, "guest/work/kext"))
    ap.add_argument("--pristine", action="store_true", help="build VIM's source unmodified (comparison)")
    a = ap.parse_args()
    for o in (["snowleopard", "lion"] if a.os == "both" else [{"sl": "snowleopard", "lion": "lion"}[a.os]]):
        build(o, os.path.abspath(a.out), a.pristine)


if __name__ == "__main__":
    main()
