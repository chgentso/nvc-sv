set -xe

SV=$TESTDIR/regress/svsim_sva_m6_1.sv

strip_noise() {
  sed -e '/^\*\* Debug: /d' \
      -e 's/\(ns\|ps\|fs\)+[0-9]*:/\1:/g' "$1" > "$2"
}

nvc --work=woff -a "$SV" -e --rtl-islands=off svsim_sva_m6_1
nvc --work=woff -r --exit-severity=failure svsim_sva_m6_1 > off.raw 2>&1
strip_noise off.raw off.txt

# Elaborate with --sv-engine=fast: verify both outer if-generate and nested
# if-generate C-cones are absorbed via svsim-gen.
NVC_SVSIM_STATS=1 nvc --work=wfast -a "$SV" -e --sv-engine=fast svsim_sva_m6_1 > elab.txt 2>&1
grep -q "SVSIM: .*gen_dev svsim-gen (4 ccones," elab.txt
grep -q "SVSIM: .*gen_dev%gen_inner svsim-gen (2 ccones," elab.txt

# Separate -r exercising persisted elab MIR + parked quiet skipping
NVC_SVSIM_RTSTATS=1 nvc --work=wfast -r --stats --exit-severity=failure svsim_sva_m6_1 > fast.raw 2>&1
grep -q "elab_mir:yes" fast.raw
grep -q "SVSIM-RT: .*ccones=6 cc_evals=" fast.raw
! grep -q "cc_parked=0 " fast.raw
sed -e '/^SVSIM-RT: /d' -e '/^\*\* Note: setup:/d' fast.raw > fast.clean
strip_noise fast.clean fast.txt
diff -u off.txt fast.txt

# NVC_CHECKER_VERIFY=1 under --sv-engine=fast (via persisted elab MIR)
NVC_CHECKER_VERIFY=1 nvc --work=wfast -r --exit-severity=failure svsim_sva_m6_1 > ver.raw 2>&1
strip_noise ver.raw ver.txt
diff -u off.txt ver.txt

# Run fallback (--no-island-fast)
nvc --work=wfast -r --no-island-fast --exit-severity=failure svsim_sva_m6_1 > fb.raw 2>&1
strip_noise fb.raw fb.txt
diff -u off.txt fb.txt

# Sanity checks on expected assertions/covers
grep -q "PASS GenHit_C" off.txt
grep -q "FAIL GenReqAck_A" off.txt
grep -q "FAIL GenMultiDis_A" off.txt
grep -q "FAIL NestedKnown_A" off.txt
grep -q "DONE dout=" off.txt
