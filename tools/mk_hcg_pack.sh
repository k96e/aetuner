#!/bin/sh
# mk_hcg_pack.sh [out.zip] - build the on-site zip for the read-only IMX385 HCG check
# (onsite/hcg_pack_README.md + snspeek + hcg_probe.sh and the scripts it needs).
set -e
REPO=$(cd "$(dirname "$0")/.." && pwd)
OUT=${1:-$REPO/dist/hcg_check.zip}
case $OUT in /*) ;; *) OUT=$(pwd)/$OUT;; esac
NAME=hcg_check
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
P=$W/$NAME
mkdir -p $P/bin $P/onsite $P/tools
cp $REPO/onsite/hcg_pack_README.md $P/README.md
cp $REPO/bin/snspeek $P/bin/
for f in fetch.sh common.sh hcg_probe.sh collect.sh; do cp $REPO/onsite/$f $P/onsite/; done
cp $REPO/tools/recv.py $REPO/tools/tn.py $P/tools/
# download list for fetch.sh: only the device-side files of this pack
( cd $P && md5sum bin/snspeek onsite/common.sh onsite/hcg_probe.sh onsite/collect.sh onsite/fetch.sh > MD5SUMS.device )
chmod 755 $P/bin/snspeek $P/onsite/*.sh
mkdir -p "$(dirname "$OUT")"; rm -f "$OUT"
( cd $W && zip -qrX "$OUT" $NAME )
echo "$OUT"; ( cd $W && find $NAME -type f | sort ); md5sum "$OUT"
