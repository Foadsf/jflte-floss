"""Minimal static reader for an ARM32 ELF shared object: VA reads, R_ARM_RELATIVE
relocations applied, dynamic symbols. Ghidra addresses = VA + 0x10000.
SPDX-License-Identifier: GPL-2.0-only"""
import struct

class Elf:
    def __init__(self, path):
        self.d = d = open(path, 'rb').read()
        phoff, = struct.unpack_from('<I', d, 0x1c)
        phentsize, phnum = struct.unpack_from('<HH', d, 0x2a)
        self.segs = []
        dyn = None
        for i in range(phnum):
            t, off, va, pa, fsz, msz, fl, al = struct.unpack_from('<8I', d, phoff + i * phentsize)
            if t == 1: self.segs.append((va, off, fsz, msz))
            if t == 2: dyn = (off, fsz)
        self.rel = {}
        self.syms = {}
        if dyn:
            tags = {}
            for j in range(0, dyn[1], 8):
                tg, v = struct.unpack_from('<iI', d, dyn[0] + j)
                tags.setdefault(tg, v)
            if 17 in tags:   # DT_REL
                ro, rs = self.off(tags[17]), tags[18]
                for j in range(0, rs, 8):
                    a, info = struct.unpack_from('<II', d, ro + j)
                    if info & 0xff == 23:       # R_ARM_RELATIVE: addend in place
                        self.rel[a] = None
            if 6 in tags and 5 in tags:
                so, st = self.off(tags[6]), self.off(tags[5])
                n = (tags[5] - tags[6]) // 16   # strtab follows symtab here
                for k in range(n):
                    nm, val, sz, inf, oth, sh = struct.unpack_from('<IIIBBH', d, so + 16 * k)
                    name = d[st + nm: d.index(b'\0', st + nm)].decode()
                    if name and val: self.syms[name] = (val, sz)

    def off(self, va):
        for sva, off, fsz, msz in self.segs:
            if sva <= va < sva + fsz: return off + va - sva
        raise KeyError(hex(va))

    def rd(self, va, n): o = self.off(va); return self.d[o:o + n]
    def u32(self, va): return struct.unpack('<I', self.rd(va, 4))[0]
    def u16(self, va): return struct.unpack('<H', self.rd(va, 2))[0]
    def is_ptr(self, va): return va in self.rel
