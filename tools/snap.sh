#!/bin/sh
# read-only snapshot; every entry is a complete command string
P=$(pidof robcat)
OUT=/mnt/ram/snap.txt
: > $OUT
run() { echo "=================== # $1" >> $OUT; sh -c "$1" >> $OUT 2>&1; }
run "uname -a"
run "uptime"
run "cat /proc/cpuinfo"
run "cat /proc/meminfo"
run "cat /proc/cmdline"
run "cat /proc/mtd"
run "mount"
run "df"
run "lsmod"
run "ps"
run "netstat -lntup"
run "ls -l /dev"
run "ls -lR /app"
run "ls -lR /xparam"
run "ls -l /upgrade"
run "md5sum /app/lib/* /lib/* /app/bin/robcat"
run "cat /proc/$P/maps"
run "cat /proc/$P/status"
run "ls -l /proc/$P/fd"
run "cat /proc/iomem"
run "cat /proc/interrupts"
for f in /proc/umap/*; do run "cat $f"; done
run "cat /proc/media-mem"
run "dmesg"
