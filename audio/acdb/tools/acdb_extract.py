#!/usr/bin/env python3
"""acdb_extract.py - static extraction of the default audio calibration tables
compiled into the GT-I9505 libaudcal.so (ACDB data layer) into a plain data file
read by the FLOSS libacdbloader.

Only data is read. No code from the library is run or copied. The table locations
come from a static read of the library's data-layer lookups (see ACDB_FORMAT.md).

Usage: acdb_extract.py libaudcal.so out.bin [--dump]
SPDX-License-Identifier: GPL-2.0-only
"""
import struct
import sys
from elfrd import Elf

# Table ids in the output file (FLOSS numbering, see ACDB_FORMAT.md)
T_ADM_TOPO, T_ASM_TOPO, T_AUDPROC, T_AUDVOL, T_AFE, T_AVSYNC, T_VOC_TOPO, \
    T_DEVPAIR, T_SIDETONE, T_VOCPROC, T_VOCVOL, T_VOCSTRM = range(1, 13)

SHA256 = 'f0a963301aff0790'  # first 16 hex of the libaudcal.so these addresses fit


class Lib:
    def __init__(self, path):
        self.e = Elf(path)

    def w(self, a, n=1):
        return [self.e.u32(a + 4 * i) for i in range(n)]

    def ptr(self, a):
        assert self.e.is_ptr(a), hex(a)
        return self.e.u32(a)

    def params(self, ptrs, n, defs, ndefs):
        """Static (no heap) branch of the stock table assembly: for entry i the
        module/param id come from defs[i] (12-byte records) and the data from the
        {data, size} record that ptrs[i] points to."""
        assert n == ndefs, (n, ndefs)
        out = []
        for i in range(n):
            mod, par, _maxsz = self.w(defs + 12 * i, 3)
            rec = self.ptr(ptrs + 4 * i)
            size = self.w(rec + 4)[0]
            data = self.e.rd(self.ptr(rec), size) if size else b''
            assert size < 0x10000 and mod, (hex(mod), size)
            out.append((mod, par, data))
        return out


def plist(params):
    b = struct.pack('<I', len(params))
    for mod, par, data in params:
        b += struct.pack('<III', mod, par, len(data)) + data
    return b


def main():
    src, dst = sys.argv[1], sys.argv[2]
    import hashlib
    if hashlib.sha256(open(src, 'rb').read()).hexdigest()[:16] != SHA256:
        sys.exit('%s is not the libaudcal.so these table addresses were read from' % src)
    L = Lib(src)
    w = L.w
    tables = {}

    # adm (COPP) topology: 451 x {devid, app id, topology}
    tables[T_ADM_TOPO] = [(struct.pack('<II', *w(0x98368 + 12 * i, 2)),
                           struct.pack('<I', w(0x98368 + 12 * i + 8)[0])) for i in range(0x1530 // 12)]
    # asm (POPP) topology: 4 x {app id, topology}
    tables[T_ASM_TOPO] = [(struct.pack('<I', w(0x99a90 + 8 * i)[0]),
                           struct.pack('<I', w(0x99a90 + 8 * i + 4)[0])) for i in range(4)]
    assert [k for k, _ in tables[T_ASM_TOPO]] == [struct.pack('<I', 0x11130 + i) for i in range(4)]

    def keyed(kbase, ksize, n, vbase, vstride, conv):
        rows = []
        for i in range(n):
            key = L.e.rd(kbase + ksize * i, ksize)
            v = w(vbase + vstride * i, vstride // 4)
            rows.append((key, conv(v)))
        return rows

    # audproc common table: 860 x key {devid, rate Hz, app id}
    tables[T_AUDPROC] = keyed(0x94a90, 12, 0x35c, 0xd9e60, 0x14, lambda v: plist(L.params(*v[1:5])))
    # audproc gain-dependent COPP table: 6976 x key {devid, app id, volume step}
    tables[T_AUDVOL] = keyed(0x9b060, 12, 0x1b40, 0x117914, 0x24, lambda v: plist(L.params(*v[1:5])))
    # AFE common table: 16 x key {devid, rate Hz}
    tables[T_AFE] = keyed(0x947f0, 8, 16, 0x117778, 0x14, lambda v: plist(L.params(*v[1:5])))
    # vocproc common table: 3945 x key {tx, rx, tx rate Hz, rx rate Hz, network, voice rate id}
    tables[T_VOCPROC] = keyed(0x7bde8, 0x18, 0xf69, 0x104264, 0x14, lambda v: plist(L.params(*v[1:5])))
    # vocproc stream table: 15 x key {network, voice rate id}
    tables[T_VOCSTRM] = keyed(0x97360, 8, 15, 0x103078, 0x14, lambda v: plist(L.params(*v[1:5])))
    # vocproc gain-dependent volume table: 7470 x key {tx, rx, network, voice rate id, step}
    tables[T_VOCVOL] = keyed(0xb0eb8, 0x14, 0x1d2e, 0xde828, 0x14, lambda v: plist(L.params(*v[1:5])))
    # voice (vocproc) topology: 113 x {devid, topology}
    tables[T_VOC_TOPO] = [(struct.pack('<I', w(0x9a0e8 + 8 * i)[0]),
                           struct.pack('<I', w(0x9a0e8 + 8 * i + 4)[0])) for i in range(0x71)]
    # valid voice device pairs: 0x2b0 bytes of {tx, rx}
    tables[T_DEVPAIR] = [(L.e.rd(0xb03c8 + 8 * i, 8), b'') for i in range(0x2b0 // 8)]
    # AFE data per device pair (sidetone): 86 x key {tx, rx}
    tables[T_SIDETONE] = keyed(0x93818, 8, 0x56, 0x1034d4, 0x14, lambda v: plist(L.params(*v[1:5])))
    # device property AVSYNC (hw delay): 112 x {devid, n, entries[n] of 8 bytes}
    rows = []
    for i in range(0x70):
        dev, n = w(0x103cf4 + 12 * i, 2)
        p = L.ptr(0x103cf4 + 12 * i + 8) if n else 0
        rows.append((struct.pack('<I', dev), struct.pack('<I', n) + (L.e.rd(p, 8 * n) if n else b'')))
    tables[T_AVSYNC] = rows

    # file: magic, value pool (each distinct value once), then tables of
    # fixed-size keys with an index into the pool (ACDB_FORMAT.md)
    pool, index = [], {}
    for tid in sorted(tables):
        for _, v in tables[tid]:
            if v not in index:
                index[v] = len(pool)
                pool.append(v)
    out = b'FACDB1\0\0' + struct.pack('<I', len(pool))
    for v in pool:
        out += struct.pack('<I', len(v)) + v + b'\0' * (-len(v) & 3)
    out += struct.pack('<I', len(tables))
    for tid in sorted(tables):
        first, conflicts = {}, 0
        for k, v in tables[tid]:          # the stock lookups are first-match linear searches
            if k in first:
                conflicts += first[k] != v
                continue
            first[k] = v
        if len(first) != len(tables[tid]):
            print('table %d: %d duplicate keys dropped (%d with a different value)'
                  % (tid, len(tables[tid]) - len(first), conflicts))
        rows = sorted(first.items())      # sorted keys: binary search on the phone
        klen = len(rows[0][0])
        assert all(len(k) == klen for k, _ in rows) and klen % 4 == 0
        out += struct.pack('<III', tid, klen, len(rows))
        for k, v in rows:
            out += k + struct.pack('<I', index[v])
    open(dst, 'wb').write(out)
    for tid in sorted(tables):
        print('table %2d: %5d entries' % (tid, len(tables[tid])))
    print('%s: %d bytes, %d distinct values' % (dst, len(out), len(pool)))


if __name__ == '__main__':
    main()
