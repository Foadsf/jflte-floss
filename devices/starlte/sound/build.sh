#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Build the free speaker tuning and its tests for the Galaxy S9 (32-bit, as the audio service is) into build/.
set -eu
cd "$(dirname "$0")"
NDK=${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}
BIN=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
rm -rf build && mkdir -p build/lib
CXX="$BIN/clang++ --target=armv7a-linux-androideabi30 -std=c++17 -O2 -static-libstdc++"
$CXX -Wall -Wextra -Werror -mfpu=neon-vfpv4 -fPIC -fvisibility=hidden -fno-exceptions -fno-rtti -fstack-protector-strong -D_FORTIFY_SOURCE=2 "-ffile-prefix-map=$(pwd)/=" -fno-ident \
    -shared -Wl,--build-id=sha1 -Wl,-soname,lib_SoundBooster_ver900.so -Wl,-z,relro,-z,now -Wl,-z,max-page-size=4096 -Wl,--exclude-libs,ALL -Wl,--no-undefined \
    -o build/lib/lib_SoundBooster_ver900.so soundbooster.cpp -lm
"$BIN/llvm-strip" --strip-unneeded build/lib/lib_SoundBooster_ver900.so
$CXX -w -o build/test_response test_response.cpp
$CXX -w -o build/test_signal test_signal.cpp
g++ -std=c++17 -g -O1 -w -fsanitize=address,undefined -fno-sanitize-recover=all -o build/test_damaged test_damaged.cpp   # for the PC
"$BIN/clang" --target=aarch64-linux-android30 -O2 -w -o build/test_speaker test_speaker.c -laaudio -lm
ls -l build/lib
