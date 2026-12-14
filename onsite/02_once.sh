#!/bin/sh
# 02_once.sh [af0] - apply once (exp_max_us=40000, auto route), observe, restore.
#
#   sh 02_once.sh        antiflicker stays on (50Hz): aetuner programs 30060 us (3 x 10 ms + 2 lines)
#                        -> in the dark Line ~1013 (29988 us), MaxLineT ~1015
#   sh 02_once.sh af0    antiflicker off: 40000 us -> Line ~1349 (sensor max at 25 fps), MaxLineT ~1351
#
# 1.1.0: --once and --once --restore keep verifying for hold_ms (3 s) and re-write if robcat's
#        ISO thread puts its stale copy back (1.0.0 report P0-2); each call therefore takes >= 3 s.
# Expected : after apply, in a dark scene (cover the lens) Line rises from 337 and SysGain drops;
#            after restore - and still 10 s later - the route is again the factory 5 nodes with
#            IntTime 337 and MaxLineT is back to 338; robcat untouched.
# Abort if : robcat pid changes, 554 disappears, IntCnt stops (aetuner is then restored automatically).
STEP=02_once
[ "$1" = "af0" ] && STEP=02_once_af0
D=$(cd "$(dirname "$0")" && pwd); . $D/common.sh; tee_self "$@"
set -e
need_files aetuner
write_test_conf
EXTRA=""
[ "$1" = "af0" ] && EXTRA="--set antiflicker_en=0"
on_fail_cleanup() { $AET -c $CONF --once --restore >/dev/null 2>&1 || true; }

say "== $STEP: aetuner --once (exp_max_us=40000 $EXTRA), then --once --restore =="
health_init
ae_report "before"
R0=$(ae_route); L0=$(ae_line); G0=$(ae_sysgain); M0=$(ae_maxlinet)

say "apply: $AET -c $CONF --once $EXTRA"
set +e
$AET -c $CONF --once $EXTRA > $T/${STEP}_apply.txt 2>&1
rc=$?
set -e
cat $T/${STEP}_apply.txt
[ $rc -eq 0 ] || fail "aetuner --once exit code $rc"
EFF_WARN=0
grep -q "shutter limit not reached" $T/${STEP}_apply.txt && EFF_WARN=1
say "waiting 5 s for the AE to converge"
sleep 5
ae_report "after apply"
isp_proc > $T/${STEP}_isp_applied.txt
L1=$(ae_line); G1=$(ae_sysgain); MT=$(ae_maxlinet)
health_check

say "restore: $AET -c $CONF --once --restore"
set +e
$AET -c $CONF --once --restore > $T/${STEP}_restore.txt 2>&1
rc=$?
set -e
cat $T/${STEP}_restore.txt
[ $rc -eq 0 ] || fail "aetuner --once --restore exit code $rc"
sleep 3
ae_report "after restore"
isp_proc > $T/${STEP}_isp_restored.txt
R2=$(ae_route); M2=$(ae_maxlinet)
say "re-check 10 s later (robcat's stale Set used to undo the restore here in 1.0.0)"
sleep 10
ae_report "restore +13 s"
R3=$(ae_route); M3=$(ae_maxlinet)
health_check

if [ "$1" = "af0" ]; then MLO=1345; MHI=1353; else MLO=1012; MHI=1018; fi
say "summary: Line $L0 -> $L1, MaxLineT $M0 -> $MT (expected $MLO..$MHI), SysGain $G0 -> $G1"
say "summary: after restore route $([ "$R2" = "$R0" ] && echo factory || echo DIFFERENT), +13 s $([ "$R3" = "$R0" ] && echo factory || echo DIFFERENT), MaxLineT $M2 / $M3 (factory $M0)"
grep "reverted the write" $T/${STEP}_apply.txt $T/${STEP}_restore.txt 2>/dev/null || true
[ "$R2" = "$R0" ] && [ "$R3" = "$R0" ] || { echo "RESULT: FAIL route after restore differs: '$R0' vs '$R2' / '$R3'"; exit 0; }
[ "$M2" = "$M0" ] && [ "$M3" = "$M0" ] || { echo "RESULT: FAIL MaxLineT after restore $M2/$M3 != factory $M0 (exposure range not restored)"; exit 0; }
if [ $EFF_WARN = 1 ]; then
    echo "RESULT: NEED_REVIEW aetuner reports the AE does not reach the computed shutter limit (see apply output)"
elif [ "$MT" -lt $MLO ] || [ "$MT" -gt $MHI ]; then
    echo "RESULT: NEED_REVIEW MaxLineT $MT outside $MLO..$MHI"
elif [ "$L0" -lt 330 ]; then
    echo "RESULT: NEED_REVIEW scene too bright (Line $L0 < 337 before): cover the lens and run again"
elif [ "$L1" -gt "$L0" ] && [ "$G1" -lt "$G0" ]; then
    echo "RESULT: PASS"
else
    echo "RESULT: NEED_REVIEW Line/SysGain did not move as expected ($L0->$L1, $G0->$G1)"
fi
