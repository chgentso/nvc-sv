#!/bin/sh
set -xe

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_ACCESS NVC_FAST_COMPILE NVC_JIT_TIER2
export NVC_SV_CORE_AUTO_MIN_FFS=1 NVC_SV_CORE_AUTO_MIN_VERTS=1

nvc --work=woff -a $TESTDIR/regress/svcore_tier2_astar1.sv \
    -e --rtl-islands=off svcore_tier2_astar1 \
    -r > off.raw 2>&1

nvc --work=wt2on -a $TESTDIR/regress/svcore_tier2_astar1.sv \
    -e --sv-engine=core svcore_tier2_astar1 \
    -r --jit-tier2=on --stats > on.raw 2>&1

nvc --work=wt2off -a $TESTDIR/regress/svcore_tier2_astar1.sv \
    -e --sv-engine=core svcore_tier2_astar1 \
    -r --jit-tier2=off --stats > t2off.raw 2>&1

grep -q '^SVCORE-RT: regions=' on.raw
grep -q 'seen=1' off.raw

grep -E '^(ASTAR|FINAL) ' off.raw   > off.out
grep -E '^(ASTAR|FINAL) ' on.raw    > on.out
grep -E '^(ASTAR|FINAL) ' t2off.raw > t2off.out
test -s off.out
diff -u off.out on.out
diff -u off.out t2off.out
