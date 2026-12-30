#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Build Android's hidl-gen for this computer into build/hidl-gen from the sources of fetch.sh.
# It needs a C++ compiler and libcrypto.a (libssl-dev). bison and flex come from PATH, or from Ubuntu packages unpacked into tools/ without installing them.
set -eu
cd "$(dirname "$0")"
CXX=${CXX:-clang++}
if ! command -v bison >/dev/null || ! command -v flex >/dev/null; then
    if [ ! -x tools/usr/bin/flex ]; then
        mkdir -p tools/deb
        (cd tools/deb && apt-get download bison flex m4 >/dev/null)
        for d in tools/deb/*.deb; do dpkg -x "$d" tools; done
    fi
    PATH=$PWD/tools/usr/bin:$PATH; M4=$PWD/tools/usr/bin/m4; BISON_PKGDATADIR=$PWD/tools/usr/share/bison
    export PATH M4 BISON_PKGDATADIR
fi
T=$PWD/src/system/tools/hidl; C=$PWD/src/system/core; J=$PWD/src/external/jsoncpp
O=$PWD/build/host; rm -rf "$O"; mkdir -p "$O"
(cd "$O" && bison -d -o hidl-gen_y.cpp "$T/hidl-gen_y.yy" && flex -o hidl-gen_l.cpp "$T/hidl-gen_l.ll") 2>"$O/parser.log" || { cat "$O/parser.log"; exit 1; }
# bison 3.8 no longer gives the scanner these two names
{ cat "$O/hidl-gen_y.hpp"; printf '#if defined(FLEX_SCANNER) && !defined(YYSTYPE)\n#define YYSTYPE yy::parser::value_type\n#define YYLTYPE yy::parser::location_type\n#endif\n'; } >"$O/hidl-gen_y.h"
rm "$O/hidl-gen_y.hpp"
sed -i 's/"hidl-gen_y.hpp"/"hidl-gen_y.h"/' "$O/hidl-gen_y.cpp"
INC="-I$O -I$T -I$T/hashing/include -I$T/host_utils/include -I$T/host_utils/include/hidl-util -I$T/utils/include -I$T/utils/include/hidl-util -I$C/base/include -I$C/liblog/include -I$C/libcutils/include -I$C/libutils/include -I$J/include"
SRC="$O/hidl-gen_y.cpp $O/hidl-gen_l.cpp $(ls $T/*.cpp) $T/hashing/Hash.cpp $T/host_utils/Formatter.cpp $T/host_utils/StringHelper.cpp $T/utils/FQName.cpp $T/utils/FqInstance.cpp"
for f in chrono_utils file liblog_symbols logging mapped_file parsebool parsenetaddress process stringprintf strings threads; do SRC="$SRC $C/base/$f.cpp"; done
for f in reader value writer; do SRC="$SRC $J/src/lib_json/json_$f.cpp"; done
for f in log_event_list log_event_write logger_name logger_read logger_write logprint properties; do SRC="$SRC $C/liblog/$f.cpp"; done
export CXX INC O
printf '%s\n' $SRC | xargs -P "$(nproc)" -n1 sh -c \
    '$CXX -std=gnu++17 -O1 -w -include cstdint -include string -include cstring $INC -c "$1" -o "$O/$(basename "$1" .cpp).o"' _
$CXX -o build/hidl-gen "$O"/*.o -l:libcrypto.a -lpthread -ldl
