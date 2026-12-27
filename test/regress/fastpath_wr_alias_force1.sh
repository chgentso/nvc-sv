#!/bin/sh
set -xe

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SV_ENGINE NVC_SIM_THREADS
export NVC_SV_CORE_AUTO_MIN_FFS=1 NVC_SV_CORE_AUTO_MIN_VERTS=1

nvc --work=woff -a $TESTDIR/regress/fastpath_wr_alias_force1.sv \
    -e --rtl-islands=off fastpath_wr_alias_force1 \
    -r > off.raw 2>&1

nvc --work=wcore -a $TESTDIR/regress/fastpath_wr_alias_force1.sv \
    -e --sv-engine=core fastpath_wr_alias_force1 \
    -r > core.raw 2>&1

nvc --work=wcore -r --wave=alias.fst --format=fst fastpath_wr_alias_force1 > wave.raw 2>&1

grep '^S[0-9]' off.raw  > off.out
grep '^S[0-9]' core.raw > core.out
grep '^S[0-9]' wave.raw > wave.out
grep -q 'S1_FORCE par=aa child=aa' off.out
grep -q 'S2_SAMPLED q=aa' off.out
diff -u off.out core.out
diff -u off.out wave.out
