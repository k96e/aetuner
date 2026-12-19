#!/bin/sh
# mkjpeg.sh - build the static libjpeg-turbo that aegrab links (JPEG output, GRAB.md section 10).
#
#   JPEG_SRC=ext/libjpeg-turbo sh toolchain/mkjpeg.sh     (bootstrap.sh runs it)
#
# Cross-compiled with toolchain/armuc-gcc (uClibc headers, Cortex-A7, softfp, Neon) into
# ext/jpeg-arm/{include,lib/libjpeg.a}.  Only the static library is built: no shared library,
# no TurboJPEG API, no arithmetic coding, no tools.  The Neon SIMD code (intrinsics) is used
# unconditionally because the compiler flags include -mfpu=neon-vfpv4 (no /proc/cpuinfo probe).
set -e
REPO=$(cd "$(dirname "$0")/.." && pwd)
EXT=${EXT:-$REPO/ext}
JPEG_SRC=${JPEG_SRC:-$EXT/libjpeg-turbo}
OUT=${JPEG_OUT:-$EXT/jpeg-arm}
BLD=$EXT/build-jpeg-arm
CC=$REPO/toolchain/armuc-gcc

command -v cmake >/dev/null 2>&1 || { echo "cmake not found (Ubuntu: sudo apt install cmake)"; exit 1; }
[ -f "$JPEG_SRC/src/jcapistd.c" ] || { echo "no libjpeg-turbo source at $JPEG_SRC"; exit 1; }
[ -f "$REPO/toolchain/crt1.o" ] || { echo "run toolchain/mksysroot.sh first (toolchain/crt1.o missing)"; exit 1; }

rm -rf "$BLD" "$OUT"
mkdir -p "$BLD" "$OUT/include" "$OUT/lib"
(
    cd "$BLD"
    cmake "$JPEG_SRC" -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=arm -DCMAKE_C_COMPILER="$CC" \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS_RELEASE="-O2 -DNDEBUG -ffunction-sections -fdata-sections" \
        -DENABLE_SHARED=0 -DENABLE_STATIC=1 -DWITH_TURBOJPEG=0 -DWITH_ARITH_ENC=0 -DWITH_ARITH_DEC=0 \
        -DWITH_SIMD=1 -DREQUIRE_SIMD=1 -DNEON_INTRINSICS=1 >cmake.log 2>&1 || { cat cmake.log; exit 1; }
    cmake --build . --target jpeg-static -- -j"$(nproc 2>/dev/null || echo 2)" >build.log 2>&1 || { cat build.log; exit 1; }
)
cp "$BLD/libjpeg.a" "$OUT/lib/"
cp "$BLD/jconfig.h" "$JPEG_SRC/src/jpeglib.h" "$JPEG_SRC/src/jmorecfg.h" "$JPEG_SRC/src/jerror.h" "$OUT/include/"
grep -q "NEON_INTRINSICS = 1" "$BLD/cmake.log" || { echo "libjpeg-turbo: Neon intrinsics not enabled (see $BLD/cmake.log)"; exit 1; }
echo "libjpeg-turbo ready: $OUT (Neon SIMD, $(wc -c <"$OUT/lib/libjpeg.a") bytes)"
