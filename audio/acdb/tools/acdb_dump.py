#!/usr/bin/env python3
"""acdb_dump.py FILE TABLE KEY... : print the parameter list of one entry as
'module param size hex' lines (TABLE ids and key words as in ACDB_FORMAT.md).
SPDX-License-Identifier: GPL-2.0-only"""
import struct, sys

def load(path):
    d = open(path, 'rb').read()
    assert d[:8] == b'FACDB1\0\0'
    o = 8; nv, = struct.unpack_from('<I', d, o); o += 4; pool = []
    for _ in range(nv):
        l, = struct.unpack_from('<I', d, o); o += 4; pool.append(d[o:o + l]); o += l + (-l & 3)
    nt, = struct.unpack_from('<I', d, o); o += 4; T = {}
    for _ in range(nt):
        tid, kl, n = struct.unpack_from('<III', d, o); o += 12; T[tid] = {}
        for _ in range(n):
            k = d[o:o + kl]; vi, = struct.unpack_from('<I', d, o + kl); o += kl + 4; T[tid][k] = pool[vi]
    return T

def params(v):
    n, = struct.unpack_from('<I', v, 0); p = 4
    for _ in range(n):
        m, pa, s = struct.unpack_from('<III', v, p); yield m, pa, v[p + 12:p + 12 + s]; p += 12 + s

if __name__ == '__main__':
    T = load(sys.argv[1]); tid = int(sys.argv[2], 0); key = [int(x, 0) for x in sys.argv[3:]]
    v = T[tid][struct.pack('<%dI' % len(key), *key)]
    for m, pa, data in params(v):
        print('0x%x 0x%x %d %s' % (m, pa, len(data), data.hex()))
