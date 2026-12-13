#!/usr/bin/env python3
"""Dump a QCCI IDL service object (format: qualcomm/qmi-framework, BSD-3) from an
ARM32 ELF shared object, statically. Usage: idl_dump.py lib.so symbol
SPDX-License-Identifier: GPL-2.0-only"""
import struct, sys

d = open(sys.argv[1], 'rb').read()
def u(fmt, off): return struct.unpack_from('<' + fmt, d, off)
shoff, = u('I', 0x20); shentsize, shnum, shstrndx = u('HHH', 0x2e)
secs = [u('10I', shoff + i * shentsize) for i in range(shnum)]
phoff, = u('I', 0x1c); phentsize, phnum = u('HH', 0x2a)
segs = [u('8I', phoff + i * phentsize) for i in range(phnum)]
def off(va):
    for t, o, v, p, fs, ms, fl, al in segs:
        if t == 1 and v <= va < v + fs: return o + va - v
    raise KeyError(hex(va))
# symbols and relocations
syms = {}; symidx = []
for s in secs:
    if s[1] == 11:  # DYNSYM
        strtab = secs[s[6]]
        for i in range(s[5] // 16):
            nm, val, sz, info, oth, shn = u('IIIBBH', s[4] + i * 16)
            name = d[strtab[4] + nm:].split(b'\0', 1)[0].decode()
            symidx.append(name); syms[name] = val
reloc = {}
for s in secs:
    if s[1] == 9:  # REL
        for i in range(s[5] // 8):
            r_off, r_info = u('II', s[4] + i * 8)
            t, si = r_info & 0xff, r_info >> 8
            if t == 23: reloc[r_off] = ('rel', None)
            elif t in (2, 21): reloc[r_off] = ('sym', symidx[si])
def ptr(va):
    r = reloc.get(va)
    if r and r[0] == 'sym': return r[1]
    return u('I', off(va))[0]
TYPES = ['u8', 'u16', 'u32', 'u64', 'enum8', 'enum16', 'string', 'agg']
def parse_elem(p):
    f = d[p]; p += 1
    if f & 0x08: f |= d[p] << 8; p += 1
    if f & 0x8000: f |= d[p] << 16; p += 1
    o = d[p]; p += 1
    if f & 0x80: o |= d[p] << 8; p += 1
    elif f & 0x200: o |= d[p] << 8 | d[p + 1] << 16; p += 2
    e = {'type': TYPES[f & 7], 'off': o, 'flags': f}
    if f & 0x40 or (f & 7) == 6:
        n = d[p]; p += 1
        if f & 0x20: n |= d[p] << 8; p += 1
        if f & 0x4000: n |= d[p] << 16 | d[p + 1] << 24; p += 2
        e['max'] = n
        if f & 0x10 and (f & 7) != 6 and not f & 0x100:
            e['len_at'] = o - d[p]; p += 1
    if (f & 7) == 7:
        e['ref'] = (d[p + 1] & 0x0f, d[p] | (d[p + 1] & 0xf0) << 4); p += 2
    if f & 0x400000: p += 4
    return e, p
def fmt_elem(e):
    s = e['type']
    if 'ref' in e: s += 'T%d.%d' % e['ref']
    if 'max' in e: s += '[%s%d]' % ('var ' if 'len_at' in e else '', e['max'])
    return s + '@%d' % e['off']
def type_table(va):
    n_types, n_msgs, n_ref = u('HHB', off(va))
    return dict(n_types=n_types, n_msgs=n_msgs, types=ptr(va + 8), msgs=ptr(va + 12), refs=ptr(va + 16), n_ref=n_ref)
def dump_type(tt, idx):
    sz, enc = u('I', off(tt['types'] + 8 * idx))[0], ptr(tt['types'] + 8 * idx + 4)
    p = off(enc); out = []
    while d[p] != 0x20:
        e, p = parse_elem(p); out.append(fmt_elem(e))
    return sz, out
def dump_msg(tt, idx):
    sz, enc = u('I', off(tt['msgs'] + 8 * idx))[0], ptr(tt['msgs'] + 8 * idx + 4)
    if not enc: return sz, []
    p = off(enc); out = []
    while True:
        fl = d[p]; p += 1
        if fl & 0x40: t = d[p]; p += 1; opt = fl & 0x0f
        else: t = fl & 0x0f; opt = 0
        e, p = parse_elem(p)
        out.append('0x%02x%s %s' % (t, ' opt(valid@-%d)' % opt if opt else '', fmt_elem(e)))
        if fl & 0x80: break
    return sz, out
so = syms[sys.argv[2]]; b = off(so)
lib, idl, svc, maxlen = u('IIII', b); nreq, nresp, nind = u('HHH', b + 16)
tables = [ptr(so + 24), ptr(so + 28), ptr(so + 32)]
tt = type_table(ptr(so + 36))
print('service 0x%x idl_version %d max_msg_len %d req %d resp %d ind %d minor %d' % (svc, idl, maxlen, nreq, nresp, nind, u('I', b + 40)[0]))
print('types %d messages %d refs %d' % (tt['n_types'], tt['n_msgs'], tt['n_ref']))
for i in range(tt['n_types']):
    sz, el = dump_type(tt, i); print('T0.%d size %d: %s' % (i, sz, ', '.join(el)))
for kind, n, tab in zip(('REQ', 'RESP', 'IND'), (nreq, nresp, nind), tables):
    for i in range(n):
        mid, mtid, ml = u('HHH', off(tab + 6 * i))
        tbl, idx = mtid >> 12, mtid & 0xfff
        if tbl: print('%s 0x%04x -> table %d msg %d max %d' % (kind, mid, tbl, idx, ml)); continue
        sz, tl = dump_msg(tt, idx)
        print('%s 0x%04x size %d max %d: %s' % (kind, mid, sz, ml, ' | '.join(tl)))
