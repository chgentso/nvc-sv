set -xe

SV=$TESTDIR/regress/svsim_sva_m6_2.sv

strip_noise() {
  sed -e '/^\*\* Debug: /d' \
      -e 's/\(ns\|ps\|fs\)+[0-9]*:/\1:/g' "$1" > "$2"
}

nvc --work=woff -a "$SV" -e --rtl-islands=off svsim_sva_m6_2
nvc --work=woff -r --exit-severity=failure svsim_sva_m6_2 > off.raw 2>&1
strip_noise off.raw off.txt

# Elaborate with --sv-engine=fast: verify for-generate C-cones absorbed
NVC_SVSIM_STATS=1 nvc --work=wfast -a "$SV" -e --sv-engine=fast svsim_sva_m6_2 > elab.txt 2>&1
grep -q "SVSIM: .*gen_lane\[0\] svsim-gen (2 ccones," elab.txt
grep -q "SVSIM: .*gen_lane\[3\] svsim-gen (2 ccones," elab.txt
grep -q "SVSIM: .*gen_wide.* svsim-gen (1 ccones," elab.txt

# Separate -r exercising persisted elab MIR + all 24 generate C-cones
NVC_SVSIM_RTSTATS=1 nvc --work=wfast -r --stats --exit-severity=failure svsim_sva_m6_2 > fast.raw 2>&1
grep -q "elab_mir:yes" fast.raw
grep -q "SVSIM-RT: .*ccones=24 cc_evals=" fast.raw
! grep -q "cc_parked=0 " fast.raw
sed -e '/^SVSIM-RT: /d' -e '/^\*\* Note: setup:/d' fast.raw > fast.clean
strip_noise fast.clean fast.txt
diff -u off.txt fast.txt

# NVC_CHECKER_VERIFY=1 under --sv-engine=fast (via persisted elab MIR)
NVC_CHECKER_VERIFY=1 nvc --work=wfast -r --exit-severity=failure svsim_sva_m6_2 > ver.raw 2>&1
strip_noise ver.raw ver.txt
diff -u off.txt ver.txt

# --sv-engine=auto must also match
nvc --work=wauto -a "$SV" -e --sv-engine=auto svsim_sva_m6_2
nvc --work=wauto -r --exit-severity=failure svsim_sva_m6_2 > auto.raw 2>&1
strip_noise auto.raw auto.txt
diff -u off.txt auto.txt

# Sanity checks: exact per-lane isolation (no cross-lane collisions)
grep -q "FAIL LaneGnt_A\[2\]" off.txt
grep -q "FAIL LaneRose_A\[2\]" off.txt
! grep -q "FAIL LaneGnt_A\[0\]" off.txt
! grep -q "FAIL LaneGnt_A\[1\]" off.txt
grep -q "FAIL LaneGnt_A\[3\]" off.txt
grep -q "FAIL WideAck_A\[0\]" off.txt
! grep -q "FAIL WideAck_A\[7\]" off.txt
grep -q "FAIL WideAck_A\[15\]" off.txt
grep -q "DONE seen=0001" off.txt
