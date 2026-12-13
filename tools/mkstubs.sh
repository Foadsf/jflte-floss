#!/usr/bin/env bash
# mkstubs.sh - link-time stub libraries for the freestanding builds (system/,
# modem/, sensors/, camera/stubs/). Output: $REPO/out/stubs/{libc,libm,liblog}.so
#  - libc.so: generated from the NDK's API 30 libc stub (same names, versions,
#    object sizes) plus the LIBC_PRIVATE ARM EABI helpers that the device's
#    bionic exports and these programs call (__aeabi_uidiv, __aeabi_l2f).
#  - liblog.so: versioned LIBLOG, as on the device (the NDK stub is unversioned).
#  - libm.so: the NDK stub.
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail
. "$(dirname "$0")/../env.sh"
S="$REPO/out/stubs"; mkdir -p "$S"
CC="$NDK_BIN/armv7a-linux-androideabi30-clang"
cp "$NDK_LIB/libm.so" "$S/"
"$NDK_BIN/llvm-readelf" --dyn-syms --wide "$NDK_LIB/libc.so" | python3 -c '
import re, sys, collections
nodes = collections.OrderedDict()
src = []
for l in sys.stdin:
    m = re.match(r"\s*\d+: [0-9a-f]+\s+(\d+) (FUNC|OBJECT)\s+(GLOBAL|WEAK)\s+\S+\s+\d+ ([^@\s]+)@@(\S+)", l)
    if not m: continue
    size, typ, bind, name, ver = m.groups()
    nodes.setdefault(ver, []).append(name)
    w = "__attribute__((weak)) " if bind == "WEAK" else ""
    src.append("%svoid %s(void) {}" % (w, name) if typ == "FUNC" else "%schar %s[%d];" % (w, name, max(int(size), 1)))
for name in ("__aeabi_uidiv", "__aeabi_l2f"):
    nodes.setdefault("LIBC_PRIVATE", []).append(name)
    src.append("void %s(void) {}" % name)
open(sys.argv[1] + "/libc_stub.c", "w").write("\n".join(src) + "\n")
open(sys.argv[1] + "/libc.map", "w").write("".join("%s { global: %s; local: *; };\n" % (v, "; ".join(n)) for v, n in nodes.items()))
' "$S"
"$CC" -shared -nostdlib -fPIC -w -fno-builtin -Wl,-soname,libc.so -Wl,--version-script,"$S/libc.map" \
    -o "$S/libc.so" "$S/libc_stub.c"
cat > "$S/liblog.map" <<'MAP'
LIBLOG { global: __android_log_print; __android_log_vprint; __android_log_write; __android_log_assert; local: *; };
MAP
printf 'void __android_log_print(void){}\nvoid __android_log_vprint(void){}\nvoid __android_log_write(void){}\nvoid __android_log_assert(void){}\n' > "$S/liblog_stub.c"
"$CC" -shared -nostdlib -fPIC -Wl,-soname,liblog.so -Wl,--version-script,"$S/liblog.map" -o "$S/liblog.so" "$S/liblog_stub.c"
