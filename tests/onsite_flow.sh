#!/bin/sh
# onsite_flow.sh - offline run of onsite/02_once.sh and 03_daemon.sh against aetuner-mock in qemu.
# Fakes: robcat pid, port 554, a /proc/umap/isp sample whose IntCnt keeps counting.
# The proc sample is static (route/Line do not follow the mock), so this checks the script
# flow, the API calls over the control socket and the result logic - not the ISP behaviour
# (that is covered by qemu_integration.py).
# usage: sh tests/onsite_flow.sh <repo> <rootfs> [03-minutes]
REPO=$(cd "${1:-.}" && pwd); ROOTFS=$(cd "${2:-$REPO/../rootfs}" && pwd); MIN=${3:-3}
SB=$(mktemp -d /tmp/aetuner_flow.XXXXXX)
FB=$SB/fakebin
T=$SB/mnt/ram/aetuner_test
mkdir -p $FB $T
fails=0
ok()  { echo "  ok   $*"; }
bad() { echo "  FAIL $*"; fails=$((fails + 1)); }

ln -s "$(command -v busybox)" $FB/sh
printf '#!/bin/sh\n[ "$1" = robcat ] && echo 4242\n' > $FB/pidof
printf '#!/bin/sh\necho "tcp        0      0 0.0.0.0:554             0.0.0.0:*               LISTEN"\n' > $FB/netstat
cat > $T/aetuner <<EOF
#!/bin/sh
AETUNER_MOCK_STATE=$SB/isp.mock exec qemu-arm -L $ROOTFS $REPO/bin/aetuner-mock "\$@"
EOF
chmod 755 $FB/* $T/aetuner
cp $REPO/onsite/*.sh $T/
cp $REPO/tests/proc_umap_isp.txt $SB/proc
( n=3018; while [ -d $SB ]; do n=$((n + 25)); sed "14s/^\( *0 *\)[0-9]*/\1$n/" $REPO/tests/proc_umap_isp.txt > $SB/proc.tmp && mv $SB/proc.tmp $SB/proc; sleep 1; done ) &
TICK=$!
export AET_ROOT=$SB AET_PROC=$SB/proc AET_PATH=$FB

echo "== 02_once.sh"
out=$(cd $T && $FB/sh 02_once.sh 2>&1)
echo "$out" | grep -E "RESULT|summary|reverted|ABORT" | sed 's/^/     /'
echo "$out" | grep -q "^RESULT: OK exp_max=30060 (AE limit 30000, measured 29988)" && ok "apply: 30060 programmed, 29988 measured" || bad "apply line"
echo "$out" | grep -q "RESULT: OK restore from $T/aetuner.state" && ok "restore uses the tmpfs state baseline" || bad "restore source"
echo "$out" | grep -q "^RESULT: NEED_REVIEW MaxLineT 338 outside 1012..1018" && ok "result logic (static proc sample -> MaxLineT review)" || bad "02 result"
[ -f $T/02_once.log ] && ok "02 log" || bad "02 log"

echo "== 03_daemon.sh $MIN min (takes ~$((MIN + 2)) min)"
out=$(cd $T && $FB/sh 03_daemon.sh $MIN 2>&1)
echo "$out" | grep -E "RESULT|WARNING|revert detected|AE limit|ABORT|differs" | sed 's/^/     /'
echo "$out" | grep -q "invalid value rejected with 400" && ok "API over the control socket (no TCP needed)" || bad "API"
echo "$out" | grep -q "AE limit expected=30000 measured=29988 ok=1" && ok "status shows the shutter-limit check" || bad "limit check"
echo "$out" | grep -q "revert detected" && ok "phase C: simulated robcat revert detected and re-applied" || bad "phase C"
echo "$out" | grep -q "^RESULT: PASS" && ok "03 RESULT: PASS" || bad "03 result"
grep -q "restore guard: robcat values stable" $T/03_aetuner.log && ok "daemon guarded /api/restore" || bad "guard"
grep -q "verified stable" $T/03_aetuner.log && ok "exit restore verified" || bad "exit hold"
[ ! -e $T/aetuner.sock ] && ok "socket removed" || bad "socket left"
kill $TICK 2>/dev/null
rm -rf $SB
echo "onsite flow: $fails failed"
[ $fails = 0 ]
