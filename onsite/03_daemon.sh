#!/bin/sh
# 03_daemon.sh [minutes] - run the daemon from /mnt/ram (no NAND writes) for ~10 min.
#
# Phases: A start + initial apply   B every API endpoint   C simulated robcat revert
#         D slow shutter 60 s        E soak, status every 30 s   F SIGTERM -> restore
# Expected : all API calls answer (over the control socket $T/aetuner.sock - lo is down);
#            status exp_limit_ok=1 (the AE really uses ~29988 us); after the simulated revert
#            overwrite_count grows and the target is back within ~1 s; slow shutter lowers fps in
#            the dark; /api/restore and SIGTERM bring the factory route back and it is STILL
#            factory 10 s later; robcat pid / RTSP / IntCnt never change.
# Abort if : health check fails -> daemon is killed with SIGTERM (restores) and the step stops.
STEP=03_daemon
D=$(cd "$(dirname "$0")" && pwd); . $D/common.sh; tee_self "$@"
set -e
MIN=${1:-10}
need_files aetuner
write_test_conf
DPID=""
on_fail_cleanup() {
    [ -n "$DPID" ] && kill -TERM $DPID 2>/dev/null && sleep 3
    $AET -c $CONF --once --restore --nolock >/dev/null 2>&1 || true
}
status() { api GET /api/status > $T/03_last_status.json 2>&1 || return 1; cat $T/03_last_status.json >> $T/03_status_history.json; echo >> $T/03_status_history.json; }
show() {
    J=$T/03_last_status.json
    say "status: exp=$(jget $J exp_time_us)us lines=$(jget $J lines) sysgain_x=$(jget $J sysgain_x) fps=$(jget $J fps) range_max=$(jget $J range_max_us) enforcing=$(jget $J enforcing) overwrites=$(jget $J overwrite_count)"
    say "        AE limit expected=$(jget $J exp_eff_us) measured=$(jget $J effective_exp_max_us) ok=$(jget $J exp_limit_ok) guard=$(jget $J guard_active) hold_rewrites=$(jget $J hold_rewrites)"
}

say "== $STEP: daemon test for $MIN min =="
health_init
ae_report "before"
R0=$(ae_route)
: > $T/03_status_history.json

say "A: starting daemon: $AET -c $CONF  (log $T/03_aetuner.log)"
$AET -c $CONF > $T/03_aetuner.log 2>&1 &
DPID=$!
i=0
until api GET /api/status > /dev/null 2>&1; do
    i=$((i + 1)); [ $i -lt 30 ] || fail "API did not come up (see $T/03_aetuner.log)"
    kill -0 $DPID 2>/dev/null || fail "daemon exited early: $(tail -n 5 $T/03_aetuner.log)"
    sleep 1
done
sleep 6     # the shutter-limit check runs ~4 s after an apply
status; show
ae_report "after start"
EFF_OK=$(jget $T/03_last_status.json exp_limit_ok)
[ "$EFF_OK" = 1 ] || say "WARNING: exp_limit_ok=$EFF_OK: $(jget $T/03_last_status.json exp_limit_msg)"
health_check

say "B: API endpoints"
for ep in /api/status /api/config /api/raw /api/orig; do
    api GET $ep > $T/03_api_$(basename $ep).json 2>&1 || fail "GET $ep failed"
    say "GET $ep ok ($(wc -c < $T/03_api_$(basename $ep).json) bytes)"
done
api GET / > $T/03_index.html 2>&1 || true
set +e
api POST /api/config "again_max=10" > $T/03_api_bad.json 2>&1; rc=$?
set -e
[ $rc -eq 1 ] && say "invalid value rejected with 400 (ok)" || fail "invalid value not rejected (rc $rc)"
api POST /api/config "exp_max_us=20000&persist=0" > $T/03_api_post1.json 2>&1 || fail "POST exp_max_us=20000 failed"
sleep 4; ae_report "exp_max_us=20000"; status; show
api POST /api/config "exp_max_us=40000&persist=0" > $T/03_api_post2.json 2>&1 || fail "POST exp_max_us=40000 failed"
sleep 4; ae_report "exp_max_us=40000"; status; show
health_check

say "C: simulated robcat revert (a second process writes robcat's snapshot back)"
OV0=$(jget $T/03_last_status.json overwrite_count)
# hold_ms=0: write once and leave, exactly like robcat's single stale Set (no hold/verify)
$AET -c $CONF --once --restore --nolock --set hold_ms=0 > $T/03_revert.txt 2>&1 || fail "revert simulation failed: $(cat $T/03_revert.txt)"
sleep 2
status; show
OV1=$(jget $T/03_last_status.json overwrite_count)
RM=$(jget $T/03_last_status.json range_max_us)
TM=$(sed -n 's/.*"target":{[^}]*"exp_max_us":\([0-9]*\).*/\1/p' $T/03_last_status.json | head -n1)
if [ "$OV1" -gt "$OV0" ] && [ "$RM" = "$TM" ]; then C_OK=1; say "revert detected ($OV0 -> $OV1) and re-applied (range_max $RM)"; else C_OK=0; say "WARNING: revert not handled as expected ($OV0 -> $OV1, range_max $RM, target $TM)"; fi
grep "changed by someone else" $T/03_aetuner.log | tail -n 3 || true
health_check

say "D: slow shutter for 60 s"
api POST /api/config "ae_mode=slowshutter&persist=0" > $T/03_api_slow.json 2>&1 || fail "POST slowshutter failed"
sleep 20; status; show; ae_report "slowshutter 20s"
sleep 40; status; show; ae_report "slowshutter 60s"
FPS_SLOW=$(jget $T/03_last_status.json fps)
api POST /api/config "ae_mode=fixfps&persist=0" > $T/03_api_fix.json 2>&1 || fail "POST fixfps failed"
sleep 10; status; show; ae_report "back to fixfps"
health_check

say "restore / enable round trip"
api POST /api/restore "" > $T/03_api_restore.json 2>&1 || fail "POST /api/restore failed"
i=0
while :; do   # the daemon guards the restore until robcat's values are stable for hold_ms
    sleep 1; i=$((i + 1))
    status; [ "$(jget $T/03_last_status.json guard_active)" = 0 ] && break
    [ $i -lt 20 ] || { say "WARNING: restore guard still active after 20 s"; break; }
done
show; ae_report "after /api/restore"
RR=$(ae_route)
sleep 10; ae_report "/api/restore +10 s"
RR2=$(ae_route)
api POST "/api/enable?on=1" "" > $T/03_api_enable.json 2>&1 || fail "POST /api/enable failed"
sleep 3; ae_report "after /api/enable"
health_check

ELAPSED=3
say "E: soak until $MIN min, status every 30 s"
END=$(( $(date +%s) + MIN * 60 - 150 ))
while [ $(date +%s) -lt $END ]; do
    sleep 30
    status || say "status failed"
    show
    grep VmRSS /proc/$DPID/status 2>/dev/null | sed 's/^/    aetuner /'
    health_check
done

say "F: SIGTERM -> restore_on_exit"
kill -TERM $DPID
i=0
while kill -0 $DPID 2>/dev/null; do i=$((i + 1)); [ $i -lt 15 ] || { kill -9 $DPID; fail "daemon did not exit"; }; sleep 1; done
DPID=""
sleep 3
ae_report "after exit"
R3=$(ae_route)
sleep 10; ae_report "exit +13 s"
R4=$(ae_route)
health_check
tail -n 5 $T/03_aetuner.log

OK=1
[ "$R3" = "$R0" ] || { OK=0; say "route after exit differs from factory"; }
[ "$R4" = "$R0" ] || { OK=0; say "route 13 s after exit differs from factory (stale robcat Set?)"; }
[ "$RR" = "$R0" ] || { OK=0; say "route after /api/restore differs from factory"; }
[ "$RR2" = "$R0" ] || { OK=0; say "route 10 s after /api/restore differs from factory"; }
[ "$EFF_OK" = 1 ] || { OK=0; say "shutter limit check: exp_limit_ok=$EFF_OK"; }
[ "$C_OK" = 1 ] || OK=0
grep -E "reverted|restore guard|shutter limit" $T/03_aetuner.log | tail -n 8 || true
say "slow-shutter fps: $FPS_SLOW (expected < 25 in the dark)"
if [ $OK = 1 ]; then echo "RESULT: PASS"; else echo "RESULT: NEED_REVIEW see messages above"; fi
