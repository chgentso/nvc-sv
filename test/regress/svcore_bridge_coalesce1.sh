set -xe

unset NVC_SV_ENGINE NVC_SVCORE_NO_BRIDGE NVC_THREADS
export NVC_SV_CORE_AUTO_MIN_FFS=1 NVC_SV_CORE_AUTO_MIN_VERTS=1

# 1. Reference: rtl-islands=off
nvc --work=woff -a $TESTDIR/regress/svcore_bridge_coalesce1.sv \
    -e --rtl-islands=off svcore_bridge_coalesce1 \
    -r > off.raw 2>&1

# 2. Core + bridges ON, T=1
nvc --work=wcore -a $TESTDIR/regress/svcore_bridge_coalesce1.sv \
    -e --sv-engine=core svcore_bridge_coalesce1 \
    -r > on1.raw 2>&1

# 3. Core + bridges ON, NVC_THREADS=4
NVC_THREADS=4 nvc --work=wcore -r svcore_bridge_coalesce1 > on4.raw 2>&1

# 4. Core + bridges OFF (comparison)
NVC_SVCORE_NO_BRIDGE=1 nvc --work=wcore -r svcore_bridge_coalesce1 > nobr.raw 2>&1

# 5. Core + --wave fallback (FST)
nvc --work=wcore -r svcore_bridge_coalesce1 --wave=out.fst > wave.raw 2>&1

# 6. Core 2-state, T=1 and T=4
nvc --2state=all --work=w2s -a $TESTDIR/regress/svcore_bridge_coalesce1.sv \
    -e --sv-engine=core svcore_bridge_coalesce1 \
    -r > on2s1.raw 2>&1
NVC_THREADS=4 nvc --2state=all --work=w2s -r svcore_bridge_coalesce1 > on2s4.raw 2>&1

nvc --2state=all --work=w2soff -a $TESTDIR/regress/svcore_bridge_coalesce1.sv \
    -e --rtl-islands=off svcore_bridge_coalesce1 \
    -r > off2s.raw 2>&1

grep -E '^(C[0-9]|SH )' off.raw   > off.out
grep -E '^(C[0-9]|SH )' on1.raw   > on1.out
grep -E '^(C[0-9]|SH )' on4.raw   > on4.out
grep -E '^(C[0-9]|SH )' nobr.raw  > nobr.out
grep -E '^(C[0-9]|SH )' wave.raw  > wave.out
grep -E '^(C[0-9]|SH )' off2s.raw > off2s.out
grep -E '^(C[0-9]|SH )' on2s1.raw > on2s1.out
grep -E '^(C[0-9]|SH )' on2s4.raw > on2s4.out

test -s off.out
diff -u off.out on1.out
diff -u off.out on4.out
diff -u off.out nobr.out
diff -u off.out wave.out
diff -u off2s.out on2s1.out
diff -u off2s.out on2s4.out
