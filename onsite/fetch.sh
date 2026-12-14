#!/bin/sh
# fetch.sh <operator-ip> [port] - download the test pack into /mnt/ram/aetuner_test and verify md5.
#   operator PC (in the directory that contains bin/ conf/ onsite/ MD5SUMS.device):
#       python -m http.server 8765
#   device (telnet):
#       mkdir -p /mnt/ram/aetuner_test && cd /mnt/ram/aetuner_test
#       wget http://<operator-ip>:8765/onsite/fetch.sh && sh fetch.sh <operator-ip>
IP=$1; PORT=${2:-8765}
[ -n "$IP" ] || { echo "usage: sh fetch.sh <operator-ip> [port]"; exit 1; }
T=${AET_ROOT:-}/mnt/ram/aetuner_test     # AET_ROOT: offline test prefix only (empty on the device)
mkdir -p $T && cd $T || exit 1
U=http://$IP:$PORT
rm -f MD5SUMS.device
wget -q $U/MD5SUMS.device || { echo "RESULT: FAIL cannot download $U/MD5SUMS.device"; exit 1; }
bad=0
while read sum path; do
    [ -n "$path" ] || continue
    f=$(basename $path)
    rm -f $f
    wget -q $U/$path -O $f || { echo "download failed: $path"; bad=1; continue; }
    got=$(md5sum $f | awk '{print $1}')
    if [ "$got" = "$sum" ]; then echo "ok   $f"; else echo "BAD  $f ($got != $sum)"; bad=1; fi
done < MD5SUMS.device
chmod 755 aetuner aeprobe aetuner-mock snspeek 2>/dev/null
# a snapshot left by 1.0.0 may hold a polluted baseline (1.0.0 report P0-3): 1.1.0 starts fresh
if [ -f aetuner.orig ] && [ ! -f aetuner.state ]; then mv -f aetuner.orig aetuner.orig.from_1.0.0; echo "note: old aetuner.orig kept as aetuner.orig.from_1.0.0"; fi
[ $bad = 0 ] && echo "RESULT: PASS all files verified in $T" || echo "RESULT: FAIL md5 mismatch - download again"
