#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Build sensors.sensorhub.so for the Galaxy S9, and with "./build.sh test" also
# run the test on this computer (needs a C compiler; takes a few seconds).
set -eu
cd "$(dirname "$0")"
NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}
BIN=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
CC="$BIN/clang --target=aarch64-linux-android33"
WARN="-std=gnu11 -O2 -Wall -Wextra -Werror"
rm -rf build && mkdir -p build
# Extra defines, e.g. EXTRA=-DBIO_MIN_PERIOD_US=9950
$CC $WARN ${EXTRA:-} -fPIC -fvisibility=hidden -fstack-protector-strong -D_FORTIFY_SOURCE=2 \
    "-ffile-prefix-map=$(pwd)/=" -fno-ident -shared -Wl,-soname,sensors.sensorhub.so \
    -Wl,--build-id=sha1 -Wl,-z,max-page-size=4096 -Wl,-z,relro,-z,now -Wl,--no-undefined -Wl,--as-needed \
    -Wl,--gc-sections -mno-outline-atomics \
    -o build/sensors.sensorhub.so sensors_starlte.c -llog -lm -ldl
"$BIN/llvm-strip" --strip-unneeded build/sensors.sensorhub.so
ls -l build/sensors.sensorhub.so
[ "${1:-}" = test ] || exit 0

HOSTCC=${HOSTCC:-cc}
TEST="$WARN -DSENSORS_TEST -g -fPIC -fvisibility=hidden -fsanitize=undefined -fno-sanitize-recover -Itest_include"
$HOSTCC $WARN -Itest_include -g -rdynamic -o build/test_sensors test_sensors.c -lm -lpthread -ldl -fsanitize=undefined
hal() { $HOSTCC $TEST -shared -o "$2" "$1" -lm; }
hal sensors_starlte.c build/host.so
build/test_sensors build/host.so
$HOSTCC $TEST -DBIO_MIN_PERIOD_US=9950 -shared -o build/slow.so sensors_starlte.c -lm
build/test_sensors build/slow.so

# Negative control: the test has to notice each of these faults.
mutant() {
    sed "$2" sensors_starlte.c >build/mutant.c
    if cmp -s build/mutant.c sensors_starlte.c; then echo "mutant '$1': nothing changed"; exit 1; fi
    cp sensor_hal.h build/
    hal build/mutant.c build/mutant.so
    if build/test_sensors build/mutant.so >build/mutant.log 2>&1; then echo "mutant '$1' NOT noticed"; exit 1; fi
    echo "fault noticed: $1 ($(grep -c FAIL build/mutant.log) checks)"
}
mutant "accelerometer scale" 's/ACCEL_LSB (8.0f/ACCEL_LSB (4.0f/'
mutant "gyro scale 1000 off" 's|/ 180.0) / 1000.0f)|/ 180.0))|'
mutant "hub time passed on unchecked" 's/if (d > ahead) ahead = d;/(void)d;/'
mutant "hub enabled before the buffer" 's/if ((e = iio_buffer(c, hub, true))) return e;/hub_enable(hub, true); if ((e = iio_buffer(c, hub, true))) return e;/'
mutant "HRM RAW silences the LEDs, as in stock" 's/if (leds) mode = BIO_MODE_LEDS;/if (leds \&\& !on(c, H_BIO_RAW)) mode = BIO_MODE_LEDS;/'
mutant "partial record thrown away" 's/s->len -= used;/s->len = 0;/'
