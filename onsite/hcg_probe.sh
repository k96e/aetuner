#!/bin/sh
# hcg_probe.sh - READ-ONLY check of the IMX385 conversion-gain state (0x3009 bit4) and of the
# facts an HCG switch would depend on.  Guide: onsite/HCG_READONLY.md
#
# Writes nothing to the sensor, the ISP, /app or /xparam.  Only files in /mnt/ram/aetuner_test.
# Sensor access: snspeek, one I2C_RDWR ioctl per block (address bytes + repeated-start read).
#
# Expected : snspeek "SNSPEEK: OK", 0x3009 = 0x02 (LCG), 0x300a = 0xf0, library md5 as analysed,
#            robcat pid unchanged, 554 listening, IntCnt grows.
# Abort if : snspeek missing/crashes, robcat pid changes, 554 disappears, IntCnt stops.
STEP=hcg_probe
D=$(cd "$(dirname "$0")" && pwd); . $D/common.sh; tee_self "$@"
SNS=$T/snspeek
LIB_MD5=eabc7d5365b646836bcba7155c19b87c      # libsns_imx385.so analysed in re/evidence/libsns_imx385_hcg.txt
BUS=${HCG_BUS:-0}                              # g_aunImx385BusInfo[0] = 0 in that library
verdict=PASS; why=""
review() { [ $verdict = FAIL ] || verdict=NEED_REVIEW; why="$why; $*"; say "REVIEW: $*"; }

say "== $STEP: read-only IMX385 register check (no sensor/ISP writes) =="
need_files snspeek
health_init
RPID=$HEALTH_PID

say "-- 1. sensor driver library"
LIB=""
for d in /app/lib /usr/lib /lib /app/bin; do [ -f $d/libsns_imx385.so ] && { LIB=$d/libsns_imx385.so; break; }; done
if [ -n "$LIB" ]; then
    m=$(md5sum $LIB | awk '{print $1}')
    say "library: $LIB md5 $m ($(wc -c < $LIB) bytes)"
    [ "$m" = "$LIB_MD5" ] && say "md5 matches the analysed copy" || review "libsns_imx385.so md5 $m differs from analysed $LIB_MD5"
else
    review "libsns_imx385.so not found in /app/lib /usr/lib /lib /app/bin"
fi
if grep -q libsns_imx385 /proc/$RPID/maps 2>/dev/null; then
    say "robcat maps: $(grep libsns_imx385 /proc/$RPID/maps | awk '{print $6}' | sort -u | tr '\n' ' ')"
else
    review "libsns_imx385 not in /proc/$RPID/maps (sensor driver statically linked or another name?)"
fi

say "-- 2. I2C topology"
ls -l /dev/i2c* 2>/dev/null > $T/hcg_dev_i2c.txt; cat $T/hcg_dev_i2c.txt
[ -e /dev/i2c-$BUS ] || review "/dev/i2c-$BUS does not exist"
for n in /sys/class/i2c-dev/*/name /sys/class/i2c-adapter/*/name; do
    [ -f $n ] && say "$n: $(cat $n)"
done
say "robcat file descriptors on i2c (the driver keeps /dev/i2c-<bus> open):"
ls -l /proc/$RPID/fd 2>/dev/null | grep -i i2c | tee $T/hcg_robcat_fd.txt
[ -s $T/hcg_robcat_fd.txt ] || say "  (none listed - the driver may have closed it after init; not an error)"
grep -q "i2c-$BUS" $T/hcg_robcat_fd.txt 2>/dev/null && say "robcat holds /dev/i2c-$BUS: bus confirmed"
say "i2c tools present (listed only, NOT run):"
for t in i2ctransfer i2cget i2cset i2cdump i2c_read i2c_write himm; do
    p=$(which $t 2>/dev/null); [ -n "$p" ] && say "  $t -> $p"
done
dmesg 2>/dev/null | grep -iE "i2c|imx385|sensor" | tail -n 20 > $T/hcg_dmesg.txt; cat $T/hcg_dmesg.txt

say "-- 3. AE state before"
ae_report "proc before"
isp_proc > $T/hcg_isp_before.txt
sleep 1
health_check

say "-- 4. sensor registers (snspeek, read-only)"
set +e
$SNS -b $BUS -n 5 -i 200 0x3000:0x30 0x3044:1 > $T/hcg_snspeek.txt 2>&1
rc=$?
cat $T/hcg_snspeek.txt
say "snspeek exit code $rc"

say "-- 5. AE state after"
sleep 1
ae_report "proc after"
isp_proc > $T/hcg_isp_after.txt
health_check

say "-- 6. cross-checks (registers vs /proc/umap/isp)"
if [ $rc -le 1 ] && grep -q "^LIVE:" $T/hcg_snspeek.txt; then
    set -- $(sed -n 's/^LIVE: GAIN=\([0-9]*\) VMAX=\([0-9]*\) SHS1=\([0-9]*\) lines=\(-*[0-9]*\).*/\1 \2 \3 \4/p' $T/hcg_snspeek.txt)
    G=$1; VM=$2; SH=$3; LN=$4
    set -- $(ae_vals); AG=$1; DG=$2; PL=$6
    ML=$(ae_maxlinet)
    exp_g=$(awk -v a=$AG -v d=$DG 'BEGIN{printf "%d", int(200*log(a/1024)/log(10)+0.5) + int(200*log(d/1024)/log(10)+0.5)}')
    say "GAIN register $G vs proc Again $AG * Dgain $DG -> expected ~$exp_g (0.1 dB units)"
    awk -v g=$G -v e=$exp_g 'BEGIN{exit !(g-e<=3 && e-g<=3)}' && say "  gain matches" \
        || review "GAIN register $G != expected $exp_g from /proc (AE moving? repeat with a still scene)"
    say "lines from registers VMAX-1-SHS1 = $LN vs proc Line $PL"
    awk -v a=$LN -v b=$PL 'BEGIN{exit !(a-b<=2 && b-a<=2)}' && say "  shutter matches" \
        || review "register lines $LN != proc Line $PL (AE moving? repeat with a still scene)"
    say "VMAX $VM vs proc MaxLine $ML (+2 expected in fixed-fps mode)"
    R9=$(sed -n 's/^HCG: reg3009=\(0x[0-9a-f]*\).*/\1/p' $T/hcg_snspeek.txt)
    echo "RESULT-HCG: reg3009=$R9 $(sed -n 's/^HCG: .*-> //p' $T/hcg_snspeek.txt)"
    [ "$R9" = "0x02" ] || review "0x3009 = $R9, the driver init writes 0x02 (FRSEL=2, LCG) - someone else changed it?"
fi
[ $rc -eq 0 ] || { [ $rc -eq 1 ] && verdict=FAIL && why="$why; snspeek identity checks failed"; }
[ $rc -ge 2 ] && { verdict=FAIL; why="$why; snspeek could not read the sensor (exit $rc)"; }

[ $verdict = PASS ] && echo "RESULT: PASS" || echo "RESULT: $verdict ${why#; }"
