#!/bin/sh
# 99_rollback.sh - back to factory: stop aetuner (it restores robcat's values on SIGTERM),
#   restore app_start.sh, delete installed files, re-enable wd.sh reboot (echo y).
STEP=99_rollback
D=$(cd "$(dirname "$0")" && pwd); . $D/common.sh; tee_self "$@"
set -e
S=$R/app/scripts/app_start.sh
say "== $STEP: rollback =="
for p in $(pidof aetuner 2>/dev/null); do
    say "SIGTERM aetuner pid $p (restore_on_exit)"
    kill -TERM $p 2>/dev/null || true
done
i=0; FORCED=0
while pidof aetuner >/dev/null 2>&1; do i=$((i + 1)); [ $i -lt 15 ] || { say "force kill"; killall -9 aetuner 2>/dev/null || true; FORCED=1; break; }; sleep 1; done
# a hard-killed aetuner could not restore by itself: write the snapshot back explicitly
if [ $FORCED = 1 ]; then
    for snap in $R/app/config/aetuner.orig $T/aetuner.orig; do
        if [ -f $snap ] && [ -x $R/app/bin/aetuner -o -x $T/aetuner ]; then
            B=$R/app/bin/aetuner; [ -x $B ] || B=$T/aetuner
            $B --once --restore --set orig_file=$snap -c /nonexistent >/dev/null 2>&1 && say "snapshot $snap written back" || true
            break
        fi
    done
fi

if [ -f $S.orig ]; then
    cp -p $S.orig $S && rm -f $S.orig && say "app_start.sh restored from backup"
elif grep -q '^# aetuner:' $S; then
    awk '/^# aetuner: exposure/ {skip=1} !skip {print} /^# aetuner: end/ {skip=0}' $S > $S.new && sh -n $S.new && mv $S.new $S && say "aetuner block removed from app_start.sh"
fi
rm -f $R/app/bin/aetuner $R/app/config/aetuner.conf $R/app/config/aetuner.conf.bak $R/app/config/aetuner.orig $R/app/config/aetuner.disable
echo y > $R/xparam/customized/wd
sync
ae_report "after rollback"
if grep -q aetuner $S || pidof aetuner >/dev/null 2>&1 || [ -f $R/app/bin/aetuner ]; then
    echo "RESULT: FAIL leftovers: $(grep -n aetuner $S) $(pidof aetuner)"
else
    echo "RESULT: PASS factory state (wd=y). Reboot recommended."
fi
