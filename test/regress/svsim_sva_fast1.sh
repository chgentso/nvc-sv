set -xe

SV=$TESTDIR/regress/svsim_sva_fast1.sv

strip_noise() {
  sed -e '/^\*\* Debug: /d' \
      -e 's/\(ns\|ps\|fs\)+[0-9]*:/\1:/g' "$1" > "$2"
}

nvc --work=woff -a "$SV" -e --rtl-islands=off svsim_sva_fast1
nvc --work=woff -r --exit-severity=failure svsim_sva_fast1 > off.raw 2>&1
strip_noise off.raw off.txt

# Elaborate with --sv-engine=fast: all 6 concurrent properties absorbed as
# C-cones, internal sampled nets stay unpublished (only the 6 ports are pub),
# and zero ejected processes.
NVC_SVSIM_STATS=1 nvc --work=wfast -a "$SV" -e --sv-engine=fast svsim_sva_fast1 > elab.txt 2>&1
grep -q "SVSIM-DESC: WFAST.SVSIM_SVA_FAST1_DUT#0 procs=21/21 .*ccone=6 ccone_helper=13" elab.txt
grep -q "SVSIM-DESC: WFAST.SVSIM_SVA_FAST1_DUT#0 .*nets=10 (pub=4 port=6 " elab.txt
! grep -q "SVSIM-DESC: WFAST.SVSIM_SVA_FAST1_DUT#0 .*ejected:" elab.txt

# Normal --sv-engine=fast run: verify fast-exit skips happen and output matches
NVC_SVSIM_RTSTATS=1 nvc --work=wfast -r --exit-severity=failure svsim_sva_fast1 > fast.raw 2>&1
grep -q "SVSIM-RT: .*ccones=6 cc_evals=" fast.raw
! grep -q "cc_skips=0 " fast.raw
sed '/^SVSIM-RT: /d' fast.raw > fast.clean
strip_noise fast.clean fast.txt
diff -u off.txt fast.txt

# NVC_CHECKER_VERIFY=1 under --sv-engine=fast
NVC_CHECKER_VERIFY=1 nvc --work=wfast -r --exit-severity=failure svsim_sva_fast1 > ver.raw 2>&1
strip_noise ver.raw ver.txt
diff -u off.txt ver.txt

# Run fallback (--no-island-fast)
nvc --work=wfast -r --no-island-fast --exit-severity=failure svsim_sva_fast1 > fb.raw 2>&1
strip_noise fb.raw fb.txt
diff -u off.txt fb.txt

# Sanity checks on expected assertions/covers
grep -q "PASS CovHit_C" off.txt
grep -q "FAIL ImplyNow_A" off.txt
grep -q "FAIL ImplyNext_A" off.txt
grep -q "FAIL KnownStage1_A" off.txt
grep -q "FAIL Delay2_A" off.txt
grep -q "DONE dout=" off.txt
