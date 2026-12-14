#!/bin/sh
# 04_install.sh [start] - install aetuner to /app and hook it into app_start.sh.
#   The only step that writes /app.  Backup: /app/scripts/app_start.sh.orig
#   sh 04_install.sh        install; takes effect at next boot
#   sh 04_install.sh start  install and start it now (same command line as at boot)
# Expected : files in place, app_start.sh contains exactly one aetuner block after "$ROBCAT &",
#            "sh -n" accepts the new script.  Emergency stop: touch /app/config/aetuner.disable
STEP=04_install
D=$(cd "$(dirname "$0")" && pwd); . $D/common.sh; tee_self "$@"
set -e
need_files aetuner aetuner.conf
S=$R/app/scripts/app_start.sh
say "== $STEP: install to /app =="
grep -q '^\$ROBCAT &' $S || fail "'\$ROBCAT &' line not found in $S - not installing"

[ -f $S.orig ] || { cp -p $S $S.orig; say "backup: $S.orig"; }
cp $T/aetuner $R/app/bin/aetuner.new && chmod 755 $R/app/bin/aetuner.new && mv $R/app/bin/aetuner.new $R/app/bin/aetuner
say "installed $R/app/bin/aetuner ($(md5sum $R/app/bin/aetuner | awk '{print $1}'))"
if [ -f $R/app/config/aetuner.conf ]; then
    cp $R/app/config/aetuner.conf $R/app/config/aetuner.conf.bak
    say "existing config kept (backup aetuner.conf.bak); new default is $T/aetuner.conf"
else
    cp $T/aetuner.conf $R/app/config/aetuner.conf
    say "installed $R/app/config/aetuner.conf"
fi
# keep the robcat snapshot taken during the tests (factory values) if there is none yet
[ -f $R/app/config/aetuner.orig ] || { [ -f $T/aetuner.orig ] && cp $T/aetuner.orig $R/app/config/aetuner.orig && say "copied snapshot to $R/app/config/aetuner.orig"; } || true

if grep -q '^# aetuner:' $S; then
    say "app_start.sh already contains the aetuner block - not adding it twice"
else
    awk '
        { print }
        /^\$ROBCAT &/ && !done {
            print "# aetuner: exposure override (skipped when /app/config/aetuner.disable exists)"
            print "if [ -x /app/bin/aetuner ] && [ ! -f /app/config/aetuner.disable ]; then"
            print "    ( sleep 30; /app/bin/aetuner -c /app/config/aetuner.conf >/mnt/ram/aetuner.boot.log 2>&1 ) &"
            print "fi"
            print "# aetuner: end"
            done = 1
        }' $S > $S.new
    sh -n $S.new || { rm -f $S.new; fail "syntax check of new app_start.sh failed"; }
    [ $(grep -c '^# aetuner:' $S.new) -eq 2 ] || { rm -f $S.new; fail "block not inserted"; }
    chmod 755 $S.new
    mv $S.new $S
    say "app_start.sh updated:"
fi
grep -n -A6 '^\$ROBCAT &' $S
sync

if [ "$1" = "start" ]; then
    if pidof aetuner >/dev/null 2>&1; then
        say "aetuner already running (pid $(pidof aetuner))"
    else
        say "starting now (log /mnt/ram/aetuner.log)"
        ( $R/app/bin/aetuner -c $R/app/config/aetuner.conf >/mnt/ram/aetuner.boot.log 2>&1 ) &
        sleep 5
        $R/app/bin/aetuner -c $R/app/config/aetuner.conf --http GET /api/status || true
        echo
    fi
fi
echo "RESULT: PASS installed. Reboot to verify autostart (aetuner starts 30 s after robcat)."
