set -xe

unset NVC_SV_ENGINE NVC_SVCORE_NO_BRIDGE NVC_THREADS
export NVC_SV_CORE_AUTO_MIN_FFS=1 NVC_SV_CORE_AUTO_MIN_VERTS=1

# 1. Reference: rtl-islands=off
nvc --work=woff -a $TESTDIR/regress/svcore_bridge_edge1.sv \
    -e --rtl-islands=off svcore_bridge_edge1 \
    -r > off.raw 2>&1

# 2. Core + bridges ON, T=1
nvc --work=wcore -a $TESTDIR/regress/svcore_bridge_edge1.sv \
    -e --sv-engine=core svcore_bridge_edge1 \
    -r > on1.raw 2>&1

# 3. Core + bridges ON, NVC_THREADS=4
NVC_THREADS=4 nvc --work=wcore -r svcore_bridge_edge1 > on4.raw 2>&1

# 4. Core + bridges OFF
NVC_SVCORE_NO_BRIDGE=1 nvc --work=wcore -r svcore_bridge_edge1 > nobr.raw 2>&1

grep -E '^(T[0-9]|XZ[12]|WOKE_|DONE)' off.raw  > off.out
grep -E '^(T[0-9]|XZ[12]|WOKE_|DONE)' on1.raw  > on1.out
grep -E '^(T[0-9]|XZ[12]|WOKE_|DONE)' on4.raw  > on4.out
grep -E '^(T[0-9]|XZ[12]|WOKE_|DONE)' nobr.raw > nobr.out

test -s off.out
diff -u off.out on1.out
diff -u off.out on4.out
diff -u off.out nobr.out

# Verify delayed waiters woke and SVA $past had zero errors
grep -q 'WOKE_POSEDGE' on1.out
grep -q 'WOKE_WAIT' on1.out
grep -q 'past_err=0' on1.out
grep -q 'wp=1 ww=1' on1.out
