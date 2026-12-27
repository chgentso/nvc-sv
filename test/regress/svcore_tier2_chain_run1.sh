#!/bin/sh
set -xe

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_ACCESS NVC_FAST_COMPILE NVC_JIT_TIER2
export NVC_SV_CORE_AUTO_MIN_FFS=1 NVC_SV_CORE_AUTO_MIN_VERTS=1

# Repeat -r invocations with --jit-tier2=on and verify order-independent
# --fast-compile / --jit-tier2=on handling.
nvc --work=wchain -a $TESTDIR/regress/svcore_tier2_mega1.sv \
    -e --sv-engine=core svcore_tier2_mega1

nvc --work=wchain -r --jit-tier2=on --stats svcore_tier2_mega1 > r1.raw 2>&1
nvc --work=wchain -r --jit-tier2=on --stats svcore_tier2_mega1 > r2.raw 2>&1
nvc --work=wchain -r --fast-compile --jit-tier2=on --stats svcore_tier2_mega1 > fc_t2.raw 2>&1
nvc --work=wchain -r --jit-tier2=on --fast-compile --stats svcore_tier2_mega1 > t2_fc.raw 2>&1

nvc --work=woff -a $TESTDIR/regress/svcore_tier2_mega1.sv \
    -e --rtl-islands=off svcore_tier2_mega1 \
    -r > off.raw 2>&1

grep -q '^SVCORE-RT: regions=' r1.raw
grep -q 'tier2=(sb=' r1.raw
grep -q 'tier2=(sb=' r2.raw
! grep -q 'tier2=' fc_t2.raw
! grep -q 'tier2=' t2_fc.raw

grep '^C[0-9]' off.raw   > off.out
grep '^C[0-9]' r1.raw    > r1.out
grep '^C[0-9]' r2.raw    > r2.out
grep '^C[0-9]' fc_t2.raw > fc_t2.out
grep '^C[0-9]' t2_fc.raw > t2_fc.out
test -s off.out
diff -u off.out r1.out
diff -u off.out r2.out
diff -u off.out fc_t2.out
diff -u off.out t2_fc.out
