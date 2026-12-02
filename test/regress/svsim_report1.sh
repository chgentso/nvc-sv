set -xe

SV=$TESTDIR/regress/svsim_report1.sv

strip_noise() {
  sed -e '/^\*\* Debug: /d' \
      -e 's/\(ns\|ps\|fs\)+[0-9]*:/\1:/g' "$1" > "$2"
}

nvc --work=woff -a "$SV" -e --rtl-islands=off svsim_report1
nvc --work=woff -r --exit-severity=failure svsim_report1 > off.raw 2>&1
strip_noise off.raw off.txt

# Elaborate with --sv-engine=fast: verify 3 live R-cones + 1 dead report,
# and NO ejected report/syscall/sva processes.
NVC_SVSIM_STATS=1 nvc --work=wfast -a "$SV" -e --sv-engine=fast svsim_report1 > elab.txt 2>&1
grep -q "SVSIM-DESC: WFAST.SVSIM_REP1_DUT#0 .*report=3 dead_report=1" elab.txt
! grep -q "SVSIM-DESC: WFAST.SVSIM_REP1_DUT#0 .*ejected:" elab.txt

# Normal --sv-engine=fast run (armed skipping enabled)
NVC_SVSIM_RTSTATS=1 nvc --work=wfast -r --exit-severity=failure svsim_report1 > fast.raw 2>&1
grep -q "SVSIM-RT: .*reports=3 report_hits=" fast.raw
sed '/^SVSIM-RT: /d' fast.raw > fast.clean
strip_noise fast.clean fast.txt
diff -u off.txt fast.txt

# --sv-engine=fast with NVC_SVSIM_ARM=0
NVC_SVSIM_ARM=0 nvc --work=wfast -r --exit-severity=failure svsim_report1 > noarm.raw 2>&1
strip_noise noarm.raw noarm.txt
diff -u off.txt noarm.txt

# --sv-engine=fast with NVC_CHECKER_VERIFY=1
NVC_CHECKER_VERIFY=1 nvc --work=wfast -r --exit-severity=failure svsim_report1 > ver.raw 2>&1
strip_noise ver.raw ver.txt
diff -u off.txt ver.txt

# Run fallback (--no-island-fast)
nvc --work=wfast -r --no-island-fast --exit-severity=failure svsim_report1 > fb.raw 2>&1
strip_noise fb.raw fb.txt
diff -u off.txt fb.txt

# Separate -e and -r exercising persisted elab_mir (no NVC_SVSIM_STATS on -e)
nvc --work=wmir -a "$SV" -e --sv-engine=fast svsim_report1
nvc --work=wmir -r --stats --exit-severity=failure svsim_report1 > mir.raw 2>&1
grep -q "elab_mir:yes" mir.raw
sed '/^\*\* Note: setup:/d' mir.raw > mir.clean
strip_noise mir.clean mir.txt
diff -u off.txt mir.txt

# Sanity checks on expected output
test "$(grep -c "R2 const_fire=1" off.txt)" -eq 6
grep -q "R1 secret_reg=10 secret_comb=45 din=21" off.txt
grep -q "R1 secret_reg=11 secret_comb=44 din=21" off.txt
grep -q "R3_FAIL din=f5" off.txt
grep -q "R3_ASSUME din=ff" off.txt
! grep -q "DEAD_NEVER_PRINTED" off.txt
grep -q "DONE dout=ff" off.txt
