#!/bin/sh
# bootstrap.sh - one-time set-up of the cross build (see BUILD.md).
#
#   sh toolchain/bootstrap.sh            # uses devroot/ (device libs committed in this repo)
#   sh toolchain/bootstrap.sh --hiview   # also fetch the HIVIEW SDK headers for `make abicheck`
#
# 1. checks the host tools (Ubuntu: apt install gcc-arm-linux-gnueabi qemu-user unifdef
#    patchelf busybox git)
# 2. fetches uClibc v0.9.33.2 (headers only are used) into ext/uClibc, pinned by commit
# 3. optionally fetches openhisilicon/HIVIEW mod/mpp/3519/inc/hisisdk into ext/HIVIEW
# 4. runs toolchain/mksysroot.sh -> toolchain/sysroot + toolchain/crt1.o
# Afterwards: make && make test
set -e
REPO=$(cd "$(dirname "$0")/.." && pwd)
EXT=${EXT:-$REPO/ext}
ROOTFS=${ROOTFS:-$REPO/devroot}
UCLIBC_URL=https://github.com/kraj/uClibc
UCLIBC_TAG=v0.9.33.2
UCLIBC_COMMIT=e12ceeed5a1af59e6b0fc7debf4bb0a90e0acde6
HIVIEW_URL=https://github.com/openhisilicon/HIVIEW
HIVIEW_COMMIT=1d904e191f24e68fb0b7388c1d8a6120a0a63fb2      # tested; any later commit has the same 3519 headers
HIVIEW_PATH=mod/mpp/3519/inc/hisisdk

missing=
for t in arm-linux-gnueabi-gcc arm-linux-gnueabi-strip unifdef patchelf git; do
    command -v $t >/dev/null 2>&1 || missing="$missing $t"
done
if [ -n "$missing" ]; then
    echo "missing host tools:$missing"
    echo "Ubuntu 24.04: sudo apt install gcc-arm-linux-gnueabi qemu-user unifdef patchelf busybox git"
    exit 1
fi
command -v qemu-arm >/dev/null 2>&1 || echo "note: qemu-arm not found - 'make' works, 'make test' needs qemu-user"
echo "host compiler: $(arm-linux-gnueabi-gcc --version | head -n 1)"

mkdir -p "$EXT"
if [ ! -f "$EXT/uClibc/include/features.h" ]; then
    echo "fetching uClibc $UCLIBC_TAG ..."
    git clone -q --depth 1 --branch $UCLIBC_TAG $UCLIBC_URL "$EXT/uClibc"
fi
got=$(git -C "$EXT/uClibc" rev-parse HEAD)
[ "$got" = "$UCLIBC_COMMIT" ] || { echo "ext/uClibc is at $got, expected $UCLIBC_COMMIT ($UCLIBC_TAG)"; exit 1; }
echo "uClibc $UCLIBC_TAG ok ($got)"

if [ "$1" = "--hiview" ] && [ ! -f "$EXT/HIVIEW/$HIVIEW_PATH/hi_comm_isp.h" ]; then
    echo "fetching HIVIEW SDK headers ..."
    git clone -q --filter=blob:none --no-checkout $HIVIEW_URL "$EXT/HIVIEW"
    git -C "$EXT/HIVIEW" sparse-checkout set $HIVIEW_PATH
    git -C "$EXT/HIVIEW" checkout -q $HIVIEW_COMMIT
fi
[ -f "$EXT/HIVIEW/$HIVIEW_PATH/hi_comm_isp.h" ] && echo "HIVIEW headers: $EXT/HIVIEW/$HIVIEW_PATH  (make abicheck SDK_INC=...)"

[ -f "$ROOTFS/lib/libuClibc-0.9.33.2.so" ] || { echo "no device rootfs at $ROOTFS"; exit 1; }
UCLIBC_SRC="$EXT/uClibc" ROOTFS="$ROOTFS" sh "$REPO/toolchain/mksysroot.sh"
echo "bootstrap done - now: make && make test"
