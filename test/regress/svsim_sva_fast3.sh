set -xe

SV=$TESTDIR/regress/svsim_sva_fast3.sv

strip_noise() {
  sed -e '/^\*\* Debug: /d' \
      -e 's/\(ns\|ps\|fs\)+[0-9]*:/\1:/g' "$1" > "$2"
}

nvc --work=woff -a "$SV" -e --rtl-islands=off svsim_sva_fast3
nvc --work=woff -r --exit-severity=failure svsim_sva_fast3 > off.raw 2>&1
strip_noise off.raw off.txt

# Separate -e and -r exercising persisted elab MIR
nvc --work=wmir -a "$SV" -e --sv-engine=fast svsim_sva_fast3
nvc --work=wmir -r --stats --exit-severity=failure svsim_sva_fast3 > mir.raw 2>&1
grep -q "elab_mir:yes" mir.raw
sed '/^\*\* Note: setup:/d' mir.raw > mir.clean
strip_noise mir.clean mir.txt
diff -u off.txt mir.txt

# NVC_CHECKER_VERIFY=1 under --sv-engine=fast (also via persisted elab MIR)
NVC_CHECKER_VERIFY=1 nvc --work=wmir -r --exit-severity=failure svsim_sva_fast3 > ver.raw 2>&1
strip_noise ver.raw ver.txt
diff -u off.txt ver.txt

# --sv-engine=auto must also match
nvc --work=wauto -a "$SV" -e --sv-engine=auto svsim_sva_fast3
nvc --work=wauto -r --exit-severity=failure svsim_sva_fast3 > auto.raw 2>&1
strip_noise auto.raw auto.txt
diff -u off.txt auto.txt

# Sanity checks
test "$(grep -c "FAIL CtrlOff_A" off.txt)" -eq 2
test "$(grep -c "FAIL CtrlKill_A" off.txt)" -eq 1
grep -q "FAIL InAssume_M" off.txt
grep -q "FAIL EndStrong_A" off.txt
grep -q "DONE q=" off.txt
