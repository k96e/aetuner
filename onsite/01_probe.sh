#!/bin/sh
# 01_probe.sh - READ-ONLY probe.  Nothing is written except /xparam/customized/wd.
#
# Expected : aeprobe prints "PROBE: PASS"; route_ex has 5 nodes equal to /proc;
#            antiflicker on @50Hz; robcat pid unchanged; 554 listening; IntCnt grows.
# Abort if : robcat pid changes, 554 disappears, IntCnt stops, or aeprobe crashes.
#            -> send $T/01_probe.log back (sh collect.sh).
STEP=01_probe
D=$(cd "$(dirname "$0")" && pwd); . $D/common.sh; tee_self "$@"
set -e
say "== $STEP: read-only probe of the AE parameters (no Set calls) =="
need_files aeprobe
say "disable wd.sh reboot while testing: echo n > $R/xparam/customized/wd"
echo n > $R/xparam/customized/wd
health_init
ae_report "proc before"
isp_proc > $T/01_isp_before.txt
cat /proc/media-mem > $T/01_media_mem.txt 2>/dev/null || true

say "running aeprobe (Get/Query + read-only VirtReg map)"
set +e
$PROBE --samples 2 > $T/01_aeprobe.txt 2>&1
rc=$?
set -e
cat $T/01_aeprobe.txt
say "aeprobe exit code $rc"

sleep 1
ae_report "proc after"
isp_proc > $T/01_isp_after.txt
health_check

if [ $rc -eq 0 ] && grep -q "PROBE: PASS" $T/01_aeprobe.txt; then
    echo "RESULT: PASS"
else
    echo "RESULT: FAIL aeprobe reported failures (see CHECK FAIL lines) - stop here and send the logs back"
fi
