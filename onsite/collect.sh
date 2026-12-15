#!/bin/sh
# collect.sh - bundle all test logs + current ISP state into /mnt/ram/aetuner_test.tar
#   then on the operator PC:  python tools/recv.py 9000 result.tar
#   and on the device:        nc <operator-ip> 9000 < /mnt/ram/aetuner_test.tar
T=/mnt/ram/aetuner_test
O=$T/collect
rm -rf $O; mkdir -p $O
cp $T/*.log $T/*.txt $T/*.json $T/test.conf $T/aetuner.orig $T/aetuner.state $O/ 2>/dev/null
cat /proc/umap/isp > $O/proc_umap_isp.txt 2>/dev/null
cat /proc/umap/vpss > $O/proc_umap_vpss.txt 2>/dev/null
cat /proc/media-mem > $O/proc_media_mem.txt 2>/dev/null
dmesg | tail -n 200 > $O/dmesg_tail.txt 2>/dev/null
ps > $O/ps.txt 2>/dev/null
netstat -lntu > $O/netstat.txt 2>/dev/null
cp /mnt/ram/aetuner.log /mnt/ram/aetuner.log.1 /mnt/ram/aetuner.boot.log /mnt/ram/vreg.txt $O/ 2>/dev/null
cp /mnt/ram/aetuner.state $O/aetuner.state.installed 2>/dev/null
ifconfig -a > $O/ifconfig.txt 2>/dev/null
cp /app/scripts/app_start.sh $O/app_start.sh.current 2>/dev/null
cat /app/config/aetuner.conf > $O/aetuner.conf.installed 2>/dev/null
cat /xparam/customized/wd > $O/wd.txt 2>/dev/null
for p in $(pidof aetuner 2>/dev/null); do cat /proc/$p/status > $O/aetuner_status_$p.txt; done
uptime > $O/uptime.txt 2>/dev/null; date >> $O/uptime.txt
cd $T
if tar -cf /mnt/ram/aetuner_test.tar collect 2>/dev/null; then
    echo "bundle: /mnt/ram/aetuner_test.tar ($(wc -c < /mnt/ram/aetuner_test.tar) bytes)"
else
    # no tar applet: concatenate into one text file instead
    for f in collect/*; do echo "=================== $f"; cat $f; done > /mnt/ram/aetuner_test.tar
    echo "bundle (text, no tar on device): /mnt/ram/aetuner_test.tar"
fi
md5sum /mnt/ram/aetuner_test.tar
echo "send it:  nc <operator-ip> 9000 < /mnt/ram/aetuner_test.tar"
echo "RESULT: PASS"
