#!/bin/sh
# READ-ONLY dump of ISP virtual-register MMBs (DDR memory in MMZ), via busybox devmem reads.
# Addresses are looked up from /proc/media-mem at runtime, never hard-coded.
OUT=/mnt/ram/vreg.txt
: > $OUT
grep -E 'name="(VirtReg[0-9]|ISPUpdateInfo|ISPFrameInfo)"' /proc/media-mem >> $OUT
grep -E 'name="(VirtReg[0-9]|ISPUpdateInfo|ISPFrameInfo)"' /proc/media-mem | \
sed -n 's/.*phys(0x\([0-9A-Fa-f]*\), 0x\([0-9A-Fa-f]*\)).*name="\([^"]*\)".*/\1 \2 \3/p' | \
while read S E N; do
    s=$((0x$S)); e=$((0x$E))
    echo "### $N 0x$S-0x$E" >> $OUT
    a=$s
    while [ $a -le $e ]; do
        printf '%08X %s\n' $a "$(devmem $a 32)" >> $OUT
        a=$((a+4))
    done
done
echo "### END" >> $OUT
