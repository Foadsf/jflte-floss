#!/usr/bin/env python3
"""gen_cal.py - generate the s5k6b2yx (front camera) calibration headers from
the phone's own tuning library, libchromatix_s5k6b2yx_preview.so.

  gen_cal.py LIBCHROMATIX OUTDIR [W H]

Writes OUTDIR/s5k6b2yx_tables.h (VFE raw-stage payloads: demux, black level /
linearization, PCA lens roll-off, demosaic, bad-pixel correction) and
OUTDIR/s5k6b2yx_cal.h (AWB reference points and weights, white-balance limits,
colour matrices, gamma, AEC targets).

The tuning values are Samsung/Qualcomm data for this sensor module. They are not
part of this repository: extract/extract.sh copies the library from your phone
and runs this script. Only the library's .data section is read, as data; no code
from it is run. Layout: the 0x208 ("legacy") chromatix struct, which the stock
camera stack uses from .data offset 8 (struct offset X = .data offset X + 8).

Requires numpy (the roll-off basis is an SVD over the six roll-off tables).
SPDX-License-Identifier: GPL-2.0-only
"""
import struct
import sys

import numpy as np

DATA_SIZE = 61944          # .data of the known libchromatix_s5k6b2yx_preview.so (0xf1f0 + 8)


def elf_data(path):
    """Return the .data section of a 32-bit little-endian ELF."""
    b = open(path, 'rb').read()
    if b[:4] != b'\x7fELF' or b[4] != 1 or b[5] != 1:
        sys.exit('%s: not a 32-bit little-endian ELF' % path)
    shoff, = struct.unpack_from('<I', b, 0x20)
    shentsize, shnum, shstrndx = struct.unpack_from('<HHH', b, 0x2e)
    sh = [struct.unpack_from('<10I', b, shoff + i * shentsize) for i in range(shnum)]
    names = sh[shstrndx]
    for s in sh:
        n = b[names[4] + s[0]:].split(b'\0', 1)[0]
        if n == b'.data':
            return b[s[4]:s[4] + s[5]]
    sys.exit('%s: no .data section' % path)


def main():
    src, outdir = sys.argv[1], sys.argv[2]
    W, H = (int(sys.argv[3]), int(sys.argv[4])) if len(sys.argv) > 4 else (1920, 1080)
    D = elf_data(src)

    def F(o, n=1): return struct.unpack_from('<%df' % n, D, o + 8)
    def I(o, n=1): return struct.unpack_from('<%di' % n, D, o + 8)
    def U16(o, n=1): return struct.unpack_from('<%dH' % n, D, o + 8)
    def U8(o, n=1): return struct.unpack_from('<%dB' % n, D, o + 8)
    def rnd(x): return int(x + (0.5 if x >= 0 else -0.5))
    def clamp(v, a, b): return max(a, min(b, v))

    if len(D) != DATA_SIZE or I(0)[0] != 0x208:
        sys.exit('%s: not the chromatix layout this was written for (.data %d bytes, version 0x%x)'
                 % (src, len(D), I(0)[0]))

    # ---- raw-domain VFE payloads ------------------------------------------
    gm = F(0x898)[0]
    ge, go, gr, gb = F(0x790, 4)
    def q7(g): return rnd(g * gm * 128) & 0x3ff                  # digital-gain multiplier 1.0
    demux = [1, q7(ge) | q7(go) << 16, q7(gb) | q7(gr) << 16, 0xca, 0x9c]

    def lin_payload(tab):
        ch = [(U16(tab + 72 * c, 8), U16(tab + 72 * c + 16, 9), F(tab + 72 * c + 36, 9)) for c in range(4)]
        w = [0]
        for c in (0, 2, 3, 1):                                     # knee words: R, Gb, B, Gr
            p = ch[c][0]
            w += [(p[2 * i] & 0xfff) << 16 | (p[2 * i + 1] & 0xfff) for i in range(4)]
        for s in range(9):                                         # LUT: per segment R, Gr, Gb, B
            for c in range(4):
                w.append((ch[c][1][s] & 0xfff) | (rnd(ch[c][2][s] * 512) & 0x3ffff) << 12)
        return w

    # PCA lens roll-off (VFE 3.3): 8-vector basis from all six tables, coefficients of table 0
    tabs = [0x53f0, 0x61c4, 0x6f98, 0x7d6c, 0x991c, 0xa6f8]
    T = np.array([[F(o + 4 + 0x374 * c, 221) for c in range(4)] for o in tabs]).reshape(6, 4, 13, 17)
    bw, bh = (W + 31) >> 5, (H + 23) // 24
    U, _, _ = np.linalg.svd(T.reshape(-1, 17).T, full_matrices=False)
    B = U[:, :8].copy()
    B[:, 0] *= np.sign(B[:, 0].sum())
    C0 = (B.T @ T[0].reshape(-1, 17).T).reshape(8, 4, 13)
    pw = [0, 0, (0x100000 // bw) & 0x1ffff | ((0x2000 // bh) & 0x3ff) << 20, (bw - 1) | (bh - 1) << 9, 0, 0, 0, 0]
    ram0, ram1 = [], []
    for j in range(17):
        b = [clamp(rnd(B[j, 0] * 2048), 0, 2047)] + [clamp(rnd(B[j, k] * 128), -128, 127) & 0xff for k in range(1, 8)]
        ram0.append(b[0] << 26 | b[1] << 17 | b[2] << 8 | b[3])
        ram1.append(b[4] << 24 | b[5] << 16 | b[6] << 8 | b[7])
    sc = [256, 256, 256, 256, 256, 512, 512, 1024]
    lim = [(0, 4095), (-256, 255), (-256, 255)] + [(-128, 127)] * 5
    for ch in (0, 1, 3, 2):                                        # HW order R, Gr, B, Gb
        for r in range(13):
            c = [clamp(rnd(C0[k, ch, r] * sc[k]), *lim[k]) for k in range(8)]
            ram0.append((c[0] & 0xfff) << 26 | (c[1] & 0x1ff) << 17 | (c[2] & 0x1ff) << 8 | (c[3] & 0xff))
            ram1.append((c[4] & 0xff) << 24 | (c[5] & 0xff) << 16 | (c[6] & 0xff) << 8 | (c[7] & 0xff))
    for v in ram0:
        pw += [v & 0xffffffff, v >> 32]
    for v in ram1:
        pw += [v, 0]

    # demosaic V3, preview normal light
    cls = 0xbf94
    w_, b_, l_, t_ = F(cls, 18), I(cls + 0x48, 18), I(cls + 0x90, 18), I(cls + 0xd8, 18)
    aG, bL = F(0xc0c0)[0], F(0xc0b8)[0]
    dw = [0, 128 | 128 << 15, 128 | 128 << 15]
    dw += [(rnd(w_[k] * 1024) & 0x3ff) | (t_[k] & 0x3ff) << 12 | (l_[k] & 0x1f) << 24 | (b_[k] & 1) << 31
           for k in range(18)]
    dw += [clamp(rnd(aG * 256), 0, 0x76) | clamp(rnd((1 - aG) * 256), 0x8a, 0xff) << 8,
           clamp(rnd(32 / (1 - 2 * aG)), 0, 0x1ff) | clamp(rnd(bL * 64), 0, 63) << 12]

    def bpc(fmin, fmax, off, en_bit):
        o = U16(off, 8)
        return [en_bit, min(U8(fmin)[0], 63) | (U8(fmax)[0] & 0x7f) << 8,
                o[1] | o[0] << 10 | o[3] << 20, o[5] | o[4] << 10 | o[2] << 20, o[7] | o[6] << 10]

    tables = {
        'DEMUX': (11, demux),
        'LINEARIZATION': (103, lin_payload(0xcc48)),
        'PCA_ROLLOFF': (120, pw),
        'DEMOSAIC': (104, dw),
        'DBPC': (107, bpc(0xbe90, 0xbe91, 0xbef4, 1)),
    }
    expect = {'DEMUX': 20, 'LINEARIZATION': 212, 'PCA_ROLLOFF': 1136, 'DEMOSAIC': 92, 'DBPC': 20}
    out = ['/* generated by tools/gen_cal.py preview %sx%s: do not edit */' % (W, H),
           '#ifndef S5K6B2YX_TABLES_H\n#define S5K6B2YX_TABLES_H\n#include <stdint.h>']
    for name, (cmd, words) in tables.items():
        assert 4 * len(words) == expect[name], (name, len(words))
        out.append('#define VFE_CMDID_%s %d' % (name, cmd))
        out.append('static const uint32_t tab_%s[%d] = {' % (name.lower(), len(words)))
        for k in range(0, len(words), 6):
            out.append('    ' + ' '.join('0x%08x,' % (w & 0xffffffff) for w in words[k:k + 6]))
        out.append('};')
    out.append('#endif')
    open(outdir + '/s5k6b2yx_tables.h', 'w').write('\n'.join(out) + '\n')

    # ---- 3A calibration (floss_3a.c) ----------------------------------------
    # AWB reference points: struct 0x7a0, 9 x {R/G, B/G, r_adj, b_adj}; the CCTs
    # are the standard ones of the named illuminants (not tuning data).
    lights = ['L_D65', 'L_D75', 'L_A', 'L_TL84', 'L_CW', 'L_H', 'L_D50', 'L_CUSTFLO', 'L_NOON']
    cct = [6500, 7500, 2850, 4180, 4100, 2300, 5000, 4000, 5500]
    def f4(x): return '%.4ff' % x
    def f5(x): return '%.5ff' % x
    c = ['/* generated by tools/gen_cal.py from the phone\'s libchromatix_s5k6b2yx_preview.so: do not edit */',
         '#ifndef S5K6B2YX_CAL_H\n#define S5K6B2YX_CAL_H']
    c.append('/* AWB reference illuminants: sensor R/G, B/G, CCT (K), gain adjust r, b */')
    c.append('#define CAL_AWB_REF { \\')
    for i, n in enumerate(lights):
        rg, bg, ra, ba = F(0x7a0 + 16 * i, 4)
        c.append('    [%s] = { %s, %s, %d, %s, %s }, \\' % (n, f5(rg), f5(bg), cct[i], f4(ra), f4(ba)))
    c.append('}')
    c.append('/* zone weight per light: indoor, outdoor, mid (struct 0x8bc) */')
    c.append('#define CAL_AWB_WEIGHT { ' + ' '.join('{ %d, %d, %d },' % I(0x8bc + 12 * i, 3) for i in range(9)) + ' }')
    c.append('#define CAL_WB_MIN { %s }' % ', '.join(f4(x) for x in F(0x89c, 3)))
    c.append('#define CAL_WB_MAX { %s }' % ', '.join(f4(x) for x in F(0x8a8, 3)))
    c.append('#define CAL_WB_INIT { %s }' % ', '.join(f4(x) for x in F(0x778, 3)))
    c.append('/* colour matrices, row-major RGB (structs 0x14c TL84 = A, 0x1e8 D65, 0x178 low light) */')
    for n, o in (('TL84', 0x14c), ('D65', 0x1e8), ('LOW', 0x178)):
        c.append('#define CAL_CCM_%s { %s }' % (n, ', '.join(f4(x) for x in F(o, 9))))
    g = U8(0x31bc, 1024)                                            # preview normal gamma, 1024 entries
    c.append('/* gamma: every 16th entry of the preview curve (struct 0x31bc) */')
    c.append('#define CAL_GAMMA_BASE { %s }' % ', '.join(str(g[16 * i]) for i in range(64)))
    tg = U8(0x1b4c, 2)
    c.append('/* AEC (struct 0x1b4c..0x1b60, 0x24c0) */')
    c.append('#define CAL_TGT_INDOOR %d\n#define CAL_TGT_OUTDOOR %d' % tg)
    c.append('#define CAL_IDX_INDOOR %d\n#define CAL_IDX_OUTDOOR %d' % I(0x1b5c, 2))
    c.append('#define CAL_TOL %d' % I(0x1b50)[0])
    c.append('#define CAL_K_STEPS %.1ff' % F(0x1b54)[0])
    c.append('#define CAL_SKIP %d' % I(0x24c0)[0])
    c.append('#endif')
    open(outdir + '/s5k6b2yx_cal.h', 'w').write('\n'.join(c) + '\n')


if __name__ == '__main__':
    main()
