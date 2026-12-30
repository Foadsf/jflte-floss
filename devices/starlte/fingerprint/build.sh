#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Build libbauthtzcommon.so for the Galaxy S9 and its test into build/.
set -eu
cd "$(dirname "$0")"
NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}
BIN=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
CC="$BIN/clang --target=aarch64-linux-android30"
MC=../deps/slsi-tee/tee/kinibi410/vendor/ClientLib/include
MCLIB=../tee/build/lib64
../deps/fetch.sh >/dev/null
[ -f "$MCLIB/libMcClient.so" ] || ../tee/build.sh
rm -rf build && mkdir -p build/mutants build/guard
FLAGS="-std=gnu11 -O2 -Wall -Wextra -Werror -fPIC -fvisibility=hidden -fstack-protector-strong -D_FORTIFY_SOURCE=2 -ffile-prefix-map=$(pwd)/= -fno-ident -I$MC"
LINK="-shared -Wl,-soname,libbauthtzcommon.so -Wl,--build-id=sha1 -Wl,-z,max-page-size=4096 -Wl,-z,relro,-z,now -Wl,-Bsymbolic -Wl,--no-undefined -L$MCLIB -lMcClient -llog"
lib() { $CC $FLAGS -o "$1" "$2" $LINK; "$BIN/llvm-strip" --strip-unneeded "$1"; }
lib build/libbauthtzcommon.so bauth_tz.c

# Negative controls: the library with one small mistake each. The test must notice every one of them.
mutant() {
    sed "$2" bauth_tz.c > build/mutants/m.c
    if cmp -s build/mutants/m.c bauth_tz.c; then echo "mutant $1 changes nothing"; exit 1; fi
    lib "build/mutants/$1.so" build/mutants/m.c
}
mutant field_dropped 's/^    q->value2 = value2;/    (void)value2;/'
mutant fields_swapped 's/a->first, a->second/&/; s/put(progress, a->progress)/put(progress, a->quality)/'
mutant timeout 's/MC_INFINITE_TIMEOUT)/10000)/'
mutant limit_off_by_one 's/if (n >= sizeof a->data) n = 0;/if (n > sizeof a->data) n = 0;/'
mutant clear_too_short 's/begin(CMD_MIGRATE, sizeof \*q, sizeof \*a)/begin(CMD_HAT, sizeof *q - 1, sizeof *a)/'
mutant no_wipe 's/^    r = verdict(CMD_MIGRATE);/    return verdict(CMD_MIGRATE);/'
mutant wrong_ta 's/case 8: return 0x2e/case 8: return 0x0e/'
mutant crash_code 's/BAUTH_TA_CRASHED = 0x43/BAUTH_TA_CRASHED = 0x15/'
mutant kept_code 's/BAUTH_SESSION_KEPT = 0x35/BAUTH_SESSION_KEPT = 0x1d/'
mutant try_lock_code 's/return pthread_mutex_trylock(&lock)/& ? 1 : 0/'
mutant close_order 's/good &= ok("free TA control block", mcFreeWsm(c->device, (uint8_t \*)\*tci));/good \&= device_close(c);/; s/^    good &= device_close(c);$/    good \&= ok("free", mcFreeWsm(c->device, (uint8_t *)*tci));/'
mutant older_ta 's/a\[3\] >= b\[3\]/a[3] > b[3]/'
rm build/mutants/m.c

# Stands in for the real client library while testing: every function stops the program.
{ for f in $("$BIN/llvm-nm" -D --undefined-only build/libbauthtzcommon.so | sed -n 's/.* \(mc[A-Z][A-Za-z]*\)$/\1/p'); do
    echo "__attribute__((visibility(\"default\"))) void $f(void) { __builtin_trap(); }"; done; } |
    $CC -shared -nostdlib -fPIC -Wl,-soname,libMcClient.so -x c - -o build/guard/libMcClient.so
$CC -std=gnu11 -O2 -Wall -Wextra -Werror -D_GNU_SOURCE -I$MC -rdynamic -pie -o build/test_bauth_tz test_bauth_tz.c -ldl
ls -l build build/mutants
