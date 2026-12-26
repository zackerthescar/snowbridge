#!/usr/bin/env bash
# Build .build/host/libsnowbridge-host.so: the VIM PassthroughOpenGL executor (third_party/vim) for Linux x86_64
# on the compat layer in src/host/compat (CGL->EGL, IOSurface, CoreFoundation subset, ...).
#
#   scripts/build-host.sh            normal build
#   SANITIZE=asan scripts/build-host.sh      -> .build/host-asan/libsnowbridge-host.so (ASan+UBSan)
#   SNOWBRIDGE_OPENCL=0 scripts/build-host.sh   build without the OpenCL executor (HELLO is refused)
#   KHR_DEBUG: runtime, SNOWBRIDGE_GL_DEBUG=1 (see docs/executor.md)
set -euo pipefail
cd "$(dirname "$0")/.."
if [ -z "${IN_NIX_SHELL:-}" ]; then exec nix develop -c "$0" "$@"; fi
ROOT=$PWD
# the executor is guest-input driven C with %llu on uint64_t (LP64): keep Nix's hardening except -Wformat-security
export NIX_HARDENING_ENABLE="stackprotector pic strictoverflow relro bindnow zerocallusedregs"
VIM=$ROOT/third_party/vim
GLSRC=$VIM/PassthroughOpenGL
COMPAT=$ROOT/src/host/compat
SAN=${SANITIZE:-}
OUT=$ROOT/.build/host${SAN:+-$SAN}
mkdir -p "$OUT/wire" "$OUT/gen" "$OUT/obj"

# 1. generated wire declarations captured from the guest SDK (fingerprint-checked, like VIM's builder)
python3 - "$VIM" "$OUT/wire" <<'PY'
import sys, tarfile, hashlib, plistlib
from pathlib import Path
vim, out = Path(sys.argv[1]), Path(sys.argv[2])
ar = vim / 'prebuilt/PassthroughOpenGL/common/host-wire.tar.xz'
ent = {}
with tarfile.open(ar) as t:
    for i in t.getmembers():
        if not i.isfile() or Path(i.name).name != i.name or i.size > 2 * 1024 * 1024 or i.name in ent:
            raise SystemExit('unexpected wire archive entry ' + i.name)
        ent[i.name] = t.extractfile(i).read()
man = plistlib.loads(ent.pop('Manifest.plist'))
gen = vim / 'scripts/generate-passthrough-opengl.py'
if man.get('Generators') != {gen.name: hashlib.sha256(gen.read_bytes()).hexdigest()} or \
   man.get('Files') != {k: hashlib.sha256(v).hexdigest() for k, v in ent.items()}:
    raise SystemExit('wire sources changed: regenerate the archive with the guest SDK')
for k, v in ent.items():
    p = out / k
    if not p.exists() or p.read_bytes() != v: p.write_bytes(v)
PY

# 2. which OpenCL executor
OPENCL=${SNOWBRIDGE_OPENCL:-1}
DEFS=(-DVIM_PASSTHROUGH_OPENGL_INPROCESS=1 -DSNOWBRIDGE_NO_VIDEO)
LIBS=(-lEGL -lOpenGL -lpthread -ldl -lm)
INCS=(-I"$OUT/wire" -I"$COMPAT" -I"$COMPAT/include" -I"$OUT/gen" -I"$VIM/PassthroughOpenCL" -I"$VIM/PassthroughVideo" -I"$ROOT/src/device")
# Vulkan is only the allocator for aliased IOSurface storage (src/host/compat/sb_alias.c); without it everything falls back to CPU copies
if pkg-config --exists vulkan 2>/dev/null; then DEFS+=(-DSB_HAVE_VULKAN=1 $(pkg-config --cflags vulkan)); LIBS+=($(pkg-config --libs vulkan)); fi
if [ "$OPENCL" = 0 ]; then DEFS+=(-DSNOWBRIDGE_NO_OPENCL); else LIBS+=(-lOpenCL); fi
CFLAGS=(-std=gnu11 -O2 -g -fno-omit-frame-pointer -fPIC -fno-strict-aliasing -Wall -Wno-misleading-indentation
        -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable -Wno-format -Wno-unused-label -Wno-int-in-bool-context -Wno-unused-value -Wno-parentheses -Wno-unused-result -Wno-address -Wno-array-bounds
        -Werror=implicit-function-declaration -Werror=int-conversion -Werror=incompatible-pointer-types)
if [ "$SAN" = asan ]; then CFLAGS+=(-fsanitize=address,undefined -fno-sanitize-recover=undefined -O1); fi
[ -f "$OUT/gen/sb-glproc.h" ] || : > "$OUT/gen/sb-glproc.h"
# placeholders so the dependency scan (-MG) finds the files generated in step 3b
[ -f "$OUT/gen/sb-writeops.h" ] || : > "$OUT/gen/sb-writeops.h"
[ -f "$OUT/gen/sb-hookcheck.h" ] || : > "$OUT/gen/sb-hookcheck.h"
[ -f "$OUT/gen/sb-opnames.h" ] || echo "static const struct { const char *name; unsigned op; } sb_opnames[] = { { 0, 0 } };" > "$OUT/gen/sb-opnames.h"

# 3. GL entry-point glue, generated from exactly what the executor sources mention
gcc -M -MG "${CFLAGS[@]}" "${DEFS[@]}" "${INCS[@]}" -include "$COMPAT/sb-preamble.h" "$GLSRC/passthrough-opengl-host.c" 2>/dev/null \
  | tr -d '\\' | tr ' ' '\n' | grep -E '\.(c|h|inc)$' | grep -v '^/nix' > "$OUT/deps.txt" || true
GLPC=$(pkg-config --variable=includedir gl)
OGL=$(pkg-config --variable=libdir opengl 2>/dev/null || true)
[ -n "$OGL" ] || OGL=$(pkg-config --libs-only-L opengl | sed 's/^-L//;s/ .*//')
python3 "$ROOT/src/host/gen-glproc.py" --deps "$OUT/deps.txt" --glext "$GLPC/GL/glext.h" --glheader "$GLPC/GL/gl.h" \
  --libopengl "$OGL/libOpenGL.so" --apple-header "$COMPAT/include/OpenGL/sb-gl-apple.h" "$COMPAT/include/OpenGL/sb-gl-hooks.h" --out "$OUT/gen"

# 3b. generated guards/tables from the wire opcode names and the hook list
python3 - "$OUT/wire/direct-opcodes.h" "$OUT/gen" <<'PY'
import re, sys
from pathlib import Path
ops, gen = Path(sys.argv[1]), Path(sys.argv[2])
# (1) opcodes that may write pixels into the draw FBO (or a texture): used to mark IOSurface textures dirty even if some GL call was not hooked
pat = re.compile(r'^(draw|multi_draw|clear|blit|copy_(pixels|tex|image)|call_list|eval_mesh|eval_point|bitmap|rect|end$|generate_mipmap|tex_(sub_)?image|compressed_tex|draw_pixels|accum|resolve|framebuffer_texture|transform_feedback|dispatch|multi_mode|apple_)')
rows = {}
for l in ops.read_text().splitlines():
    m = re.match(r'#define DG_OP_(\w+) (\d+)u', l)
    if m and pat.match(m.group(1)): rows[int(m.group(2))] = m.group(1)
top = max(rows) + 1 if rows else 1
out = ['/* generated: DG_OP_* that can render/copy into the bound draw framebuffer */', f'#define SB_WRITEOPS_N {top}',
       'static const unsigned char sb_op_writes[SB_WRITEOPS_N] = {'] + [f' [{k}] = 1, /* {v} */' for k, v in sorted(rows.items())] + ['};']
(gen / 'sb-writeops.h').write_text('\n'.join(out) + '\n')
# (1b) opcode name table for the test-only SNOWBRIDGE_TEST_SLOW_OP=<name>:<ms> hook
names = [(m.group(1), int(m.group(2))) for l in ops.read_text().splitlines() for m in [re.match(r'#define DG_OP_(\w+) (\d+)u', l)] if m]
(gen / 'sb-opnames.h').write_text('static const struct { const char *name; unsigned op; } sb_opnames[] = {\n' +
    ''.join(f' {{ "{n}", {v}u }},\n' for n, v in names) + ' { "draw", 0x10006u }, { "flush_drawable_state", 0x1003eu }, { "read_drawable", 0x10003u },\n { 0, 0 } };\n')
# (2) every hooked GL name must still be macro-mapped at the end of the executor translation unit
hooks = re.findall(r'^#define (gl\w+) sb_hook_\w+', (gen / 'sb-glproc.h').read_text(), re.M)
chk = ['/* generated: the executor TU must never lose a compat hook macro (see passthrough-opengl-mipmap-host.h) */']
for n in hooks: chk += [f'#ifndef {n}', f'#error "hook macro {n} was undefined inside the executor: calls would bypass the compat layer"', '#endif']
(gen / 'sb-hookcheck.h').write_text('\n'.join(chk) + '\n')
PY

# 4. compile: executor TU (hidden visibility, one exported entry) + compat objects (default visibility)
cc "${CFLAGS[@]}" "${DEFS[@]}" "${INCS[@]}" -fvisibility=hidden -include "$COMPAT/sb-preamble.h" -c "$GLSRC/passthrough-opengl-host.c" -o "$OUT/obj/executor.o"
for f in cf iosurface iosurface_consts cgl_egl cgl_iosurface pixelstore ycbcr policy glproc apple_emul dispatch zero_init sb_alias sb_present; do
  cc "${CFLAGS[@]}" "${DEFS[@]}" -DGL_GLEXT_PROTOTYPES=1 -DSB_COMPAT_INTERNAL=1 -I"$COMPAT" -I"$COMPAT/include" -I"$OUT/gen" -c "$COMPAT/$f.c" -o "$OUT/obj/$f.o"
done
cc "${CFLAGS[@]}" -I"$COMPAT" -c "$OUT/gen/glproc-table.c" -o "$OUT/obj/glproc-table.o"
# link aside and rename: a QEMU that dlopens during a rebuild must get the old library or the new one, never a partial file
cc -shared "${CFLAGS[@]}" ${SB_LDEXTRA:-} -o "$OUT/libsnowbridge-host.so.new" "$OUT"/obj/*.o ${SB_EXTRA_OBJ:-} "${LIBS[@]}"
mv "$OUT/libsnowbridge-host.so.new" "$OUT/libsnowbridge-host.so"
echo "built $OUT/libsnowbridge-host.so"
