set -xe

unset NVC_FAST_COMPILE NVC_JIT_TIER2 NVC_SV_ENGINE
export NVC_SV_CORE_AUTO_MIN_FFS=1 NVC_SV_CORE_AUTO_MIN_VERTS=1

nvc --work=wdef -a $TESTDIR/regress/cli_fast_compile1.sv \
    -e --sv-engine=core cli_fast_compile1 \
    -r > def.raw 2>&1

nvc --fast-compile --work=wfc -a $TESTDIR/regress/cli_fast_compile1.sv \
    -e --fast-compile --sv-engine=core cli_fast_compile1 \
    -r --fast-compile > fc.raw 2>&1

nvc --work=wt2off -a $TESTDIR/regress/cli_fast_compile1.sv \
    -e --sv-engine=core --jit-tier2=off cli_fast_compile1 \
    -r --jit-tier2=off > t2off.raw 2>&1

nvc --work=wt2on -a $TESTDIR/regress/cli_fast_compile1.sv \
    -e --sv-engine=core --jit-tier2=on cli_fast_compile1 \
    -r --jit-tier2=on > t2on.raw 2>&1

nvc --work=wt2auto -a $TESTDIR/regress/cli_fast_compile1.sv \
    -e --sv-engine=core --jit-tier2=auto cli_fast_compile1 \
    -r --jit-tier2=auto > t2auto.raw 2>&1

grep '^ACC ' def.raw > def.out
test -s def.out
for f in fc t2off t2on t2auto; do
   grep '^ACC ' $f.raw > $f.out
   diff -u def.out $f.out
done
