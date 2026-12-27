set -xe

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_ACCESS NVC_FAST_COMPILE NVC_JIT_TIER2
export NVC_SV_CORE_AUTO_MIN_FFS=1 NVC_SV_CORE_AUTO_MIN_VERTS=1

nvc --work=woff -a $TESTDIR/regress/svcore_tier2_mega1.sv \
    -e --rtl-islands=off svcore_tier2_mega1 \
    -r > off.raw 2>&1

nvc --work=wt2on -a $TESTDIR/regress/svcore_tier2_mega1.sv \
    -e --sv-engine=core svcore_tier2_mega1 \
    -r --jit-tier2=on --stats > on.raw 2>&1

nvc --work=wt2off -a $TESTDIR/regress/svcore_tier2_mega1.sv \
    -e --sv-engine=core svcore_tier2_mega1 \
    -r --jit-tier2=off --stats > t2off.raw 2>&1

nvc --fast-compile --work=wfc -a $TESTDIR/regress/svcore_tier2_mega1.sv \
    -e --fast-compile --sv-engine=core svcore_tier2_mega1 \
    -r --fast-compile --stats > fc.raw 2>&1

grep -q '^SVCORE-RT: regions=' on.raw
! grep -q 'tier2=' t2off.raw
! grep -q 'tier2=' fc.raw

grep '^C[0-9]' off.raw   > off.out
grep '^C[0-9]' on.raw    > on.out
grep '^C[0-9]' t2off.raw > t2off.out
grep '^C[0-9]' fc.raw    > fc.out
test -s off.out
diff -u off.out on.out
diff -u off.out t2off.out
diff -u off.out fc.out
