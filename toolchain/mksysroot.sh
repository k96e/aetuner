#!/bin/sh
# mksysroot.sh - build the uClibc-0.9.33.2 header sysroot + link dirs used by armuc-gcc.
# Only COPIES header files from the uClibc source (mirrors its install_headers rules) and
# the device's own runtime libraries; no foreign build system is executed.
#   UCLIBC_SRC  uClibc git checkout at tag v0.9.33.2   (default <repo>/ext/uClibc, see bootstrap.sh)
#   ROOTFS      device runtime libs                     (default <repo>/devroot; or a full export
#               unpacked with toolchain/prep_rootfs.sh)
# Needs: arm-linux-gnueabi-gcc (for crt1.o + kernel uapi headers), unifdef, patchelf.
set -e
TC=$(cd "$(dirname "$0")" && pwd)
U=${UCLIBC_SRC:-$TC/../ext/uClibc}
ROOTFS=${ROOTFS:-$TC/../devroot}
S=$TC/sysroot
KH=${KERNEL_HEADERS:-/usr/arm-linux-gnueabi/include}
[ -f $U/include/features.h ] || { echo "uClibc source not found at $U"; exit 1; }
[ -f $ROOTFS/lib/libuClibc-0.9.33.2.so ] || { echo "device rootfs not found at $ROOTFS"; exit 1; }
rm -rf $S; mkdir -p $S/usr/include/bits $S/usr/include/sys $S/lib
I=$S/usr/include
cp -a $U/include/. $I/
cp $U/libc/sysdeps/linux/common/bits/*.h $I/bits/
cp $U/libc/sysdeps/linux/arm/bits/*.h $I/bits/            # arch overrides common
cp $U/libpthread/nptl/sysdeps/unix/sysv/linux/bits/*.h $I/bits/
cp $U/libpthread/nptl/sysdeps/unix/sysv/linux/arm/bits/pthreadtypes.h $U/libpthread/nptl/sysdeps/unix/sysv/linux/arm/bits/semaphore.h $I/bits/
cp $U/libpthread/nptl/sysdeps/pthread/bits/libc-lock.h $U/libpthread/nptl/sysdeps/pthread/bits/stdio-lock.h $I/bits/
cp $U/libpthread/nptl/sysdeps/pthread/pthread.h $I/
cp $U/libpthread/nptl/semaphore.h $I/
cp $U/libc/sysdeps/linux/common/sys/*.h $I/sys/
cp $U/libc/sysdeps/linux/arm/sys/*.h $I/sys/
if [ -r $U/libc/sysdeps/linux/arm/fpu_control.h ]; then cp $U/libc/sysdeps/linux/arm/fpu_control.h $I/; else cp $U/libc/sysdeps/linux/common/fpu_control.h $I/; fi
cp $U/libc/sysdeps/linux/common/dl-osinfo.h $U/libc/sysdeps/linux/common/hp-timing.h $I/
for d in linux asm asm-generic mtd; do cp -a $KH/$d $I/; done      # kernel uapi headers (armel)
cp $TC/uClibc_config.h $I/bits/uClibc_config.h
# emulate uClibc extra/scripts/install_headers.sh: unifdef -U_LIBC + strip *_hidden_proto lines
OUT=$S/usr/include.clean; rm -rf $OUT; mkdir -p $OUT
TMPF=$(mktemp)
( cd $I && find . -type d ) | while read d; do mkdir -p "$OUT/$d"; done
( cd $I && find . -type f ) | while read f; do
  case "$(basename $f)" in libc-*.h) continue;; esac
  case "$f" in ./linux/*|./asm/*|./asm-generic/*|./mtd/*) cp "$I/$f" "$OUT/$f"; continue;; esac
  unifdef -U_LIBC -U__UCLIBC_GEN_LOCALE -U__NO_CTYPE "$I/$f" > $TMPF 2>/dev/null && rc=0 || rc=$?
  if [ $rc -ge 2 ]; then cp "$I/$f" $TMPF; fi   # unifdef parse error: _LIBC is undefined anyway
  sed -e '/^rtld_hidden_proto[ 	]*([a-zA-Z0-9_]*)$/d' \
      -e '/^lib\(c\|m\|resolv\|dl\|intl\|rt\|nsl\|util\|crypt\|pthread\)_hidden_proto[ 	]*([a-zA-Z0-9_]*)$/d' $TMPF > "$OUT/$f"
done
rm -f $TMPF
rm -rf $I; mv $OUT $I
# device runtime libs
cp -a $ROOTFS/lib/. $S/lib/
# link-time library dir: only device libs, unversioned names (gcc's own search paths are disabled)
L=$S/linklib; rm -rf $L; mkdir -p $L
for n in c:libc.so.0 dl:libdl.so.0 pthread:libpthread.so.0 m:libm.so.0 rt:librt.so.0; do
  ln -s ../lib/${n#*:} $L/lib${n%%:*}.so; done
for f in $ROOTFS/app/lib/*.so; do ln -s $(cd $(dirname $f) && pwd)/$(basename $f) $L/$(basename $f); done
# link-time-only copies of the HiSilicon libs carrying SONAME=/app/lib/<name>:
# the device's ld-uClibc ignores DT_RPATH/DT_RUNPATH (built without LDSO_RUNPATH),
# but loads a DT_NEEDED that contains '/' straight from that path.  The device
# libraries themselves are untouched; only the NEEDED strings of our binary change.
A=$S/linkabs; rm -rf $A; mkdir -p $A
for n in lib_hiae libisp libmpi lib_hidefog libVoiceEngine libupvqe libdnvqe; do
  cp $ROOTFS/app/lib/$n.so $A/$n.so
  patchelf --set-soname /app/lib/$n.so $A/$n.so
done
# startup object
arm-linux-gnueabi-gcc -mcpu=cortex-a7 -mfloat-abi=softfp -c $TC/crt1.S -o $TC/crt1.o
echo "sysroot ready: $S"
