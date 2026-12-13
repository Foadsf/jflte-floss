# env.sh - toolchain and dependency locations shared by every build script.
# Override NDK or DEPS in the environment if yours live elsewhere.
# SPDX-License-Identifier: Apache-2.0
REPO="${REPO:-$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)}"
NDK="${NDK:-$HOME/Android/Sdk/ndk/28.2.13676358}"
NDK_BIN="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin"
NDK_LIB="$NDK/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/lib/arm-linux-androideabi/30"
DEPS="${DEPS:-$REPO/deps}"
[ -x "$NDK_BIN/clang" ] || { echo "Android NDK 28.2.13676358 not found at $NDK (set NDK=...)" >&2; exit 1; }
