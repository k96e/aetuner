#!/bin/sh
# onsite_selftest.sh - offline checks of the on-site scripts with busybox sh:
#  * proc extraction helpers against the real /proc/umap/isp sample
#  * 04_install.sh / 99_rollback.sh on a sandbox copy of the device's app_start.sh
# usage: busybox sh tests/onsite_selftest.sh <repo> <rootfs>
REPO=$(cd "${1:-.}" && pwd); ROOTFS=${2:-$REPO/../rootfs}
SB=$(mktemp -d /tmp/aetuner_sb.XXXXXX)
fails=0
ok()  { echo "  ok   $*"; }
bad() { echo "  FAIL $*"; fails=$((fails + 1)); }

echo "== helpers on the device proc sample"
export AET_ROOT=$SB AET_PROC=$REPO/tests/proc_umap_isp.txt
. $REPO/onsite/common.sh
[ "$(intcnt)" = 3018 ] && ok "intcnt" || bad "intcnt '$(intcnt)'"
[ "$(ae_vals)" = "16228 3057 1036 49014 4786 337" ] && ok "ae_vals" || bad "ae_vals '$(ae_vals)'"
[ "$(ae_line)" = 337 ] && ok "ae_line" || bad "ae_line"
[ "$(ae_sysgain)" = 49014 ] && ok "ae_sysgain" || bad "ae_sysgain"
[ "$(ae_maxlinet)" = 338 ] && ok "ae_maxlinet (glued columns)" || bad "ae_maxlinet '$(ae_maxlinet)'"
[ "$(ae_fps)" = 25.00 ] && ok "ae_fps" || bad "ae_fps '$(ae_fps)'"
[ "$(ae_route)" = "1:1024:1024:1024;1:16384:1024:1024;337:16384:1024:1024;337:16384:16384:1024;337:16384:16384:4096;" ] && ok "ae_route" || bad "ae_route '$(ae_route)'"

echo "== 04_install.sh / 99_rollback.sh in a sandbox"
mkdir -p $SB/app/scripts $SB/app/bin $SB/app/config $SB/xparam/customized $SB/mnt/ram/aetuner_test
cp $ROOTFS/app/scripts/app_start.sh $SB/app/scripts/app_start.sh
cp $SB/app/scripts/app_start.sh $SB/orig_app_start.sh
echo y > $SB/xparam/customized/wd
T=$SB/mnt/ram/aetuner_test
cp $REPO/bin/aetuner $T/aetuner; cp $REPO/conf/aetuner.conf $T/aetuner.conf
cp $REPO/onsite/*.sh $T/
out=$(cd $T && busybox sh 04_install.sh 2>&1)
echo "$out" | grep -q "RESULT: PASS" && ok "install RESULT: PASS" || { bad "install"; echo "$out"; }
S=$SB/app/scripts/app_start.sh
[ "$(grep -c '^# aetuner:' $S)" = 2 ] && ok "one aetuner block (2 markers)" || bad "markers"
awk '/^\$ROBCAT &/{getline; print; exit}' $S | grep -q '^# aetuner: exposure' && ok "block right after \$ROBCAT &" || bad "block position"
grep -q '( sleep 30; /app/bin/aetuner -c /app/config/aetuner.conf' $S && ok "boot command uses real /app paths" || bad "boot command"
busybox sh -n $S && ok "sh -n of new app_start.sh" || bad "syntax"
# the loop must still come after our block
awk '/^# aetuner: end/{e=NR} /^while true/{w=NR} END{exit !(e && w && e < w)}' $S && ok "block is before the endless loop" || bad "block after loop"
[ -x $SB/app/bin/aetuner ] && [ -f $SB/app/config/aetuner.conf ] && [ -f $S.orig ] && ok "files + backup installed" || bad "files"
out=$(cd $T && busybox sh 04_install.sh 2>&1)
[ "$(grep -c '^# aetuner:' $S)" = 2 ] && ok "second install does not duplicate the block" || bad "duplicate"
[ -f $T/04_install.log ] && ok "step log written to \$T/04_install.log" || bad "no log"
out=$(cd $T && busybox sh 99_rollback.sh 2>&1)
echo "$out" | grep -q "RESULT: PASS" && ok "rollback RESULT: PASS" || { bad "rollback"; echo "$out"; }
cmp -s $S $SB/orig_app_start.sh && ok "app_start.sh byte-identical to the original" || bad "app_start.sh differs"
[ ! -e $SB/app/bin/aetuner ] && [ ! -e $SB/app/config/aetuner.conf ] && [ ! -e $S.orig ] && ok "installed files removed" || bad "leftovers"
[ "$(cat $SB/xparam/customized/wd)" = y ] && ok "wd = y" || bad "wd"
# rollback without backup: block removal path
cp $SB/orig_app_start.sh $S
(cd $T && busybox sh 04_install.sh >/dev/null 2>&1); rm -f $S.orig
(cd $T && busybox sh 99_rollback.sh >/dev/null 2>&1)
cmp -s $S $SB/orig_app_start.sh && ok "rollback without .orig removes the block exactly" || bad "block removal"
for f in $REPO/onsite/*.sh; do busybox sh -n $f || bad "syntax $f"; done
ok "syntax of all on-site scripts"
rm -rf $SB
echo "onsite selftest: $fails failed"
[ $fails = 0 ]
