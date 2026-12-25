#!/usr/bin/env python3
"""Generate the GL entry-point glue for the executor from the sources it is built from.

For every gl* identifier the executor sources mention, classify it:
  * exported by libOpenGL.so (core GL up to 4.6 incl. compatibility)   -> called directly, linker resolves
  * anything else declared in <GL/glext.h> (ARB/EXT/NV/APPLE/...)        -> called through a pointer that is
                                                                      loaded by eglGetProcAddress at runtime
  * declared nowhere                                                       -> hard error (fix sb-gl-apple.h)
and record, for every name, which GL versions / extensions declare it (parsed from glext.h's own
`#ifndef GL_ARB_foo ... #endif /* GL_ARB_foo */` blocks).  A name is *supported* at runtime only if the
probe context reports one of those versions/extensions: eglGetProcAddress under libglvnd returns a
dispatch stub for every name, so a non-NULL pointer says nothing.

Outputs (in --out): sb-glproc.h  (macros redirecting pointer-called names), glproc-table.c
"""
import argparse, re, subprocess, sys
from pathlib import Path

ap = argparse.ArgumentParser()
ap.add_argument('--deps', required=True, help='file listing executor source files, one per line')
ap.add_argument('--glext', required=True)
ap.add_argument('--glheader', required=True)
ap.add_argument('--libopengl', required=True)
ap.add_argument('--apple-header', required=True, nargs='+')
ap.add_argument('--out', required=True)
a = ap.parse_args()

# ---- names used by the executor (also strings: dlsym(RTLD_DEFAULT,"glFoo")) -------------------------
used = set()
for f in Path(a.deps).read_text().split():
    p = Path(f)
    if p.suffix in ('.c', '.h', '.inc') and 'compat/include' not in f:
        used |= set(re.findall(r'\bgl[A-Z][A-Za-z0-9_]*\b', p.read_text(errors='replace')))
# names the compat layer itself defines/needs in the table
used |= {'glGetStringi', 'glGetString'}

# ---- libOpenGL exports ----------------------------------------------------------------------------
nm = subprocess.run(['nm', '-D', '--defined-only', a.libopengl], capture_output=True, text=True, check=True).stdout
exported = {l.split()[-1] for l in nm.splitlines() if l.split() and l.split()[-1].startswith('gl')}

# ---- declarations: which block declares which function ---------------------------------------------
decl = {}      # name -> set(tokens)
proto = {}     # name -> True if declared anywhere
real_proto = set()   # declared by the registry headers themselves
block = None
decl_re = re.compile(r'\bAPIENTRY\s+(gl[A-Za-z0-9_]+)\s*\(')
for path in (a.glext, a.glheader, *a.apple_header):
    block = None
    for line in Path(path).read_text(errors='replace').splitlines():
        m = re.match(r'#ifndef\s+(GL_[A-Za-z0-9_]+)\s*$', line)
        if m and not m.group(1).endswith('_H'):
            block = m.group(1)
        m = decl_re.search(line)
        if m:
            proto[m.group(1)] = True
            if path in (a.glext, a.glheader): real_proto.add(m.group(1))
            if block:
                decl.setdefault(m.group(1), set()).add(block)
        elif re.search(r'\b(gl[A-Z][A-Za-z0-9_]*)\s*\(', line) and path in a.apple_header and 'sb_' not in line:
            for n in re.findall(r'\b(gl[A-Z][A-Za-z0-9_]*)\s*\(', line):
                proto[n] = True
# apple header names carry their tokens through `/* SB_REQUIRES GL_APPLE_xxx */` comments on the same line
for line in (l for p in a.apple_header for l in Path(p).read_text().splitlines()):
    m = re.search(r'/\*\s*SB_REQUIRES\s+([A-Za-z0-9_ ,]+?)\s*\*/', line)
    if m:
        for n in re.findall(r'\b(gl[A-Z][A-Za-z0-9_]*)\s*\(', line):
            decl.setdefault(n, set()).update(t.strip() for t in m.group(1).split(','))

# emulations: `/* SB_EMULATE glFoo sb_emul_glFoo : TOKEN, TOKEN */` in the apple header
emul = {}
for line in (l for p in a.apple_header for l in Path(p).read_text().splitlines()):
    m = re.search(r'/\*\s*SB_EMULATE\s+(gl\w+)\s+(sb_\w+)\s*:\s*([A-Za-z0-9_ ,]+?)\s*\*/', line)
    if m:
        emul[m.group(1)] = (m.group(2), [t.strip() for t in m.group(3).split(',')])
        decl[m.group(1)] = set(emul[m.group(1)][1])
        proto[m.group(1)] = True
used |= set(emul)
# Names that are neither exported nor declared (spelled only inside strings or macro fragments such as
# "glFog[fi]v", or APPLE/SGI entry points no header carries) get a table entry marked unavailable.
# A *call* to one fails to compile (implicit declaration is an error), so this is safe.
undeclared = sorted(n for n in used if n not in exported and n not in proto and n not in emul)
indirect = sorted(n for n in used if n not in exported and n in proto and n not in emul)
direct = sorted(n for n in used if n in exported)
emul_ptr = sorted(n for n in emul if n not in exported and n in real_proto)   # hooked extension names keep a loaded pointer to the real function
missing = []
for n in undeclared:
    decl[n] = {'SB_UNAVAILABLE'}

out = Path(a.out); out.mkdir(parents=True, exist_ok=True)
h = ['/* generated by gen-glproc.py - do not edit */', '#ifndef SB_GLPROC_H', '#define SB_GLPROC_H',
     '#ifdef __cplusplus', 'extern "C" {', '#endif']
for n in indirect:
    h.append(f'extern __typeof__(&{n}) sb_glp_{n};')
    h.append(f'#define {n} (*sb_glp_{n})')
for n in sorted(emul):
    h.append(f'#define {n} {emul[n][0]}')
h += ['#ifdef __cplusplus', '}', '#endif', '#endif']
(out / 'sb-glproc.h').write_text('\n'.join(h) + '\n')

def version_tokens(ts):
    return sorted(t for t in ts if re.match(r'GL_VERSION_\d_\d$', t))
c = ['/* generated by gen-glproc.py - do not edit */', '#include <stddef.h>', '#include "glproc.h"']
for n in indirect + emul_ptr:
    c.append(f'void *sb_glp_{n};')
for n in sorted(emul):
    c.append(f'extern void {emul[n][0]}();')
c.append('const struct sb_glproc sb_glproc_table[] = {')
for n in sorted(set(indirect) | set(direct) | set(undeclared) | set(emul)):
    toks = sorted(decl.get(n, set()))
    tk = ', '.join(f'"{t}"' for t in toks)
    ptr = f'(void **)&sb_glp_{n}' if (n in indirect or n in emul_ptr) else 'NULL'
    em = f'(void *){emul[n][0]}' if n in emul else 'NULL'
    c.append(f'  {{ "{n}", {ptr}, {em}, {len(toks)}, (const char *const []){{ {tk if tk else "NULL"} }} }},')
c.append('};')
c.append('const unsigned sb_glproc_count = sizeof(sb_glproc_table) / sizeof(sb_glproc_table[0]);')
(out / 'glproc-table.c').write_text('\n'.join(c) + '\n')
print(f'glproc: {len(direct)} direct, {len(indirect)} via pointer, {len(emul)} emulated, {len(undeclared)} unavailable-only', file=sys.stderr)
if missing:
    print('undeclared GL entry points (add to src/host/compat/include/OpenGL/sb-gl-apple.h):', file=sys.stderr)
    print('  ' + ' '.join(missing), file=sys.stderr)
    sys.exit(1)
