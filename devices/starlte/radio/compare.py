#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Compare two builds of a library: names, types and sizes of the exported symbols, and every slot of the vtables, VTTs and construction vtables.

compare.py STOCK FREE [--user LIB]... [--with LIB]...
--user: a program or library that imports from STOCK; --with: libraries that must provide what FREE imports.
The names of hidden functions come from the symbol table: of the .gnu_debugdata section in STOCK, and of ../names/ next to FREE."""
import argparse, lzma, os, re, subprocess, sys, tempfile
BIN = os.environ.get('NDK', os.path.expanduser('~/Android/Sdk/ndk/28.2.13676358')) + '/toolchains/llvm/prebuilt/linux-x86_64/bin/'
def run(tool, *a): return subprocess.run([BIN + tool, *a], capture_output=True, text=True, check=True).stdout
def demangle(n): return subprocess.run([BIN + 'llvm-cxxfilt', n], capture_output=True, text=True).stdout.strip()
class Lib:
    def __init__(s, path):
        s.data = open(path, 'rb').read(); s.defs = {}; s.undef = {}; s.at = {}; s.rel = {}; s.seg = []
        for l in run('llvm-readelf', '--dyn-syms', '-W', path).splitlines():
            m = re.match(r'\s*\d+: ([0-9a-f]{16})\s+(\S+) (\w+)\s+(\w+)\s+(\w+)\s+(\w+) (\S+)', l)
            if not m: continue
            v, size, typ, bind, vis, ndx, name = m.groups(); name = name.split('@')[0]
            if ndx == 'UND': s.undef[name] = bind; continue
            s.defs[name] = (typ, bind, int(size, 0), int(v, 16)); s.at.setdefault(int(v, 16), set()).add(name)
        for l in run('llvm-readelf', '-lW', path).splitlines():
            m = re.match(r'\s+LOAD\s+(\S+) (\S+) \S+ (\S+)', l)
            if m: s.seg.append([int(x, 16) for x in m.groups()])
        for l in run('llvm-readelf', '-rW', path).splitlines():
            m = re.match(r'([0-9a-f]{16})\s+[0-9a-f]+ R_AARCH64_(\w+)\s*(.*)', l)
            if not m: continue
            where, kind, rest = m.groups()
            if kind == 'RELATIVE': s.rel[int(where, 16)] = ('at', int(rest.split()[-1], 16) if rest.split() else s.word(int(where, 16)))   # RELR keeps the value in place
            else:
                p = rest.split()
                if len(p) > 1: s.rel[int(where, 16)] = ('sym', p[1].split('@')[0], int(p[3], 16) if len(p) > 3 else 0)
        s.hidden = {}
        names = os.path.join(os.path.dirname(path), '../names', os.path.basename(path))
        with tempfile.NamedTemporaryFile() as t:
            for l in run('llvm-readelf', '-SW', path).splitlines():
                m = re.search(r'\.gnu_debugdata\s+PROGBITS\s+\S+ (\S+) (\S+)', l)
                if m: off, size = (int(x, 16) for x in m.groups()); t.write(lzma.decompress(s.data[off:off + size])); t.flush(); names = t.name
            if os.path.exists(names):
                for l in run('llvm-readelf', '--syms', '-W', names).splitlines():
                    m = re.match(r'\s*\d+: ([0-9a-f]{16})\s+\S+ (?:FUNC|OBJECT)\s+\w+\s+\w+\s+\d+ (\S+)', l)
                    if m: s.hidden.setdefault(int(m[1], 16), set()).add(re.sub(r'\.(llvm\.)?\d+$', '', m[2]))
    def word(s, a):
        for off, va, size in s.seg:
            if va <= a < va + size: return int.from_bytes(s.data[off + a - va:off + a - va + 8], 'little', signed=True)
    def slot(s, a):
        r = s.rel.get(a)
        if r is None: return {str(s.word(a))}
        if r[0] == 'sym': return {r[1] + (f'+{r[2]}' if r[2] else '')}
        t = r[1]
        if t in s.at or t in s.hidden: return s.at.get(t, set()) | s.hidden.get(t, set())
        for n, (typ, _, size, v) in s.defs.items():   # inside a table (VTT entries)
            if typ == 'OBJECT' and v <= t < v + size: return {f'{n}+{t - v}'}
        return {'local code or data'}
p = argparse.ArgumentParser(); p.add_argument('stock'); p.add_argument('free'); p.add_argument('--user', action='append', default=[]); p.add_argument('--with', dest='deps', action='append', default=[])
o = p.parse_args(); a, b = Lib(o.stock), Lib(o.free); bad = 0
own = lambda n: not re.match(r'_ZN?K?St3__1|_ZT[VIS]NSt3__1', n)
miss = [n for n in a.defs if n not in b.defs]
print(f'exports: stock {len(a.defs)}, free {len(b.defs)}, stock names missing in free: {len([n for n in miss if own(n)])} of the interfaces, {len([n for n in miss if not own(n)])} of the C++ library')
for n in miss:
    bad += own(n); print('  missing', demangle(n))
extra = [n for n in b.defs if n not in a.defs]
print(f'names only in free: {len([n for n in extra if own(n)])} of the interfaces, {len([n for n in extra if not own(n)])} of the C++ library')
for n in extra:
    print('  extra', demangle(n))
for n in a.defs:
    if n in b.defs:
        x, y = a.defs[n], b.defs[n]
        if x[0] != y[0] or (x[0] == 'OBJECT' and x[2] != y[2]): bad += 1; print('  DIFFERENT type or size', demangle(n), x[:3], y[:3])
        elif x[1] != y[1]: print('  other binding', demangle(n), x[1], y[1])
tables = [n for n in a.defs if re.match(r'_ZT[VTC]', n)]; slots = unknown = 0
for n in tables:
    if n not in b.defs: continue
    for i in range(0, a.defs[n][2], 8):
        x, y = a.slot(a.defs[n][3] + i), b.slot(b.defs[n][3] + i); slots += 1
        unknown += any('local code' in z for z in (*x, *y))
        if not x & y: bad += 1; print(f'  DIFFERENT slot {i // 8} of {demangle(n)}: {x} {y}')
print(f'tables compared: {len(tables)}, slots: {slots}, without a name on one side: {unknown}')
need = [sorted(re.findall(r'NEEDED.*\[(.*)\]', run('llvm-readelf', '-dW', f))) for f in (o.stock, o.free)]
print('needed libraries equal:', need[0] == need[1], '' if need[0] == need[1] else need)
for u in o.user:
    l = Lib(u); w = [n for n in l.undef if n in a.defs]; lost = [n for n in w if n not in b.defs]; bad += len([n for n in lost if own(n)])
    print(f'{os.path.basename(u)}: imports {len(w)} names that stock exports, {len(lost)} missing in free', *map(demangle, lost))
if o.deps:
    have = set().union(*[Lib(f).defs for f in o.deps]); lost = [n for n, bind in b.undef.items() if n not in have and n not in b.defs and bind != 'WEAK']
    bad += len(lost); print(f'free imports {len(b.undef)} names, not found in the given libraries: {len(lost)}', *map(demangle, lost))
    new = [n for n in b.undef if n not in a.undef]; print(f'imports that stock does not have: {len(new)}', *map(demangle, new))
print('RESULT', 'different' if bad else 'equal', bad); sys.exit(bool(bad))
