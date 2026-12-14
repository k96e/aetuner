#!/bin/sh
# prep_rootfs.sh - unpack the device file export into a rootfs directory usable by
# mksysroot.sh (link targets) and by qemu-arm -L (make test).
#
#   sh toolchain/prep_rootfs.sh <device_files.zip | device_files.tar | directory> <rootfs-dir>
#
# The export contains /lib (uClibc 0.9.33.2 + ld-uClibc) and /app/lib (HiSilicon MPI libs).
# A .zip export (e.g. made on Windows) does not keep symbolic links: libc.so.0,
# ld-uClibc.so.0, libm.so.0 ... arrive as EMPTY files.  The linker then cannot resolve
# libc symbols ("undefined reference to strerror") and qemu cannot load the binaries.
# This script turns every empty uClibc runtime name back into the symlink uClibc
# installs (libX.so.0 -> libX-0.9.33.2.so, libc.so.0 -> libuClibc-0.9.33.2.so).
# The real library files are never modified.
set -e
SRC=$1
OUT=$2
[ -n "$SRC" ] && [ -n "$OUT" ] || { echo "usage: $0 <device_files.zip|.tar|dir> <rootfs-dir>"; exit 1; }
[ -e "$OUT" ] && [ -n "$(ls -A "$OUT" 2>/dev/null)" ] && { echo "$OUT exists and is not empty"; exit 1; }
mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
case "$SRC" in
  *.zip) unzip -q "$SRC" -d "$TMP" ;;
  *.tar|*.tar.gz|*.tgz) tar -xf "$SRC" -C "$TMP" ;;
  *) [ -d "$SRC" ] || { echo "$SRC: not a .zip, .tar or directory"; exit 1; }
     cp -a "$SRC/." "$TMP/" ;;
esac
# the export may or may not have a top-level device_files/ directory
TOP=$TMP
[ -d "$TOP/lib" ] || TOP=$(dirname "$(find "$TMP" -maxdepth 3 -type f -name 'libuClibc-0.9.33.2.so' | head -n 1)")/..
[ -f "$TOP/lib/libuClibc-0.9.33.2.so" ] || { echo "no lib/libuClibc-0.9.33.2.so in $SRC"; exit 1; }
[ -f "$TOP/app/lib/libmpi.so" ] || { echo "no app/lib/libmpi.so in $SRC"; exit 1; }
cp -a "$TOP/." "$OUT/"

V=0.9.33.2
cd "$OUT/lib"
fixed=0
link() {   # link <name> <target>: only replaces a missing or EMPTY regular file
    if [ -L "$1" ]; then return 0; fi
    if [ -e "$1" ] && [ -s "$1" ]; then return 0; fi
    [ -f "$2" ] || { echo "  warning: $2 missing, $1 left as is"; return 0; }
    rm -f "$1"
    ln -s "$2" "$1"
    echo "  $1 -> $2"
    fixed=$((fixed + 1))
}
echo "repairing uClibc runtime links in $OUT/lib:"
link ld-uClibc.so.0 ld-uClibc-$V.so
link libc.so.0 libuClibc-$V.so
for n in crypt dl m nsl pthread resolv rt util; do link lib$n.so.0 lib$n-$V.so; done
link libthread_db.so.1 libthread_db-$V.so
# libstdc++ in /lib is a link to a file that is not part of the export; aetuner does not use it
for f in libstdc++.so libstdc++.so.6; do
    if [ -f "$f" ] && [ ! -s "$f" ]; then echo "  note: $f is empty (not needed by aetuner), left as is"; fi
done
echo "$fixed link(s) restored"

# sanity: every library aetuner links against must be a real ELF file now
for f in ld-uClibc.so.0 libc.so.0 libdl.so.0 libm.so.0 libpthread.so.0 librt.so.0 \
         ../app/lib/lib_hiae.so ../app/lib/libisp.so ../app/lib/libmpi.so ../app/lib/lib_hidefog.so \
         ../app/lib/libVoiceEngine.so ../app/lib/libupvqe.so ../app/lib/libdnvqe.so; do
    head -c 4 "$f" | grep -q 'ELF' || { echo "ERROR: $OUT/lib/$f is not an ELF file"; exit 1; }
done
echo "rootfs ready: $OUT"
