set -xe

SV=$TESTDIR/regress/svsim_sva_fast2.sv

strip_noise() {
  sed -e '/^\*\* Debug: /d' \
      -e 's/\(ns\|ps\|fs\)+[0-9]*:/\1:/g' "$1" > "$2"
}

nvc --work=woff -a "$SV" -e --rtl-islands=off svsim_sva_fast2
nvc --work=woff -r --exit-severity=failure svsim_sva_fast2 > off.raw 2>&1
strip_noise off.raw off.txt

NVC_SVSIM_STATS=1 nvc --work=wfast -a "$SV" -e --sv-engine=fast svsim_sva_fast2 > elab.txt 2>&1
grep -q "SVSIM-DESC: WFAST.SVSIM_SVA_FAST2_DUT#0 .*ccone=6 ccone_helper=" elab.txt

nvc --work=wfast -r --exit-severity=failure svsim_sva_fast2 > fast.raw 2>&1
strip_noise fast.raw fast.txt
diff -u off.txt fast.txt

# Verify exact (leaf_mask, disable) and quiet-skip decisions against kernel
NVC_CHECKER_VERIFY=1 nvc --work=wfast -r --exit-severity=failure svsim_sva_fast2 > ver.raw 2>&1
strip_noise ver.raw ver.txt
diff -u off.txt ver.txt

# Sanity checks: aborted attempts must not double-fail; real fails must fire
grep -q "FAIL Past_A" off.txt
grep -q "FAIL MustHold_A" off.txt
! grep -q "FAIL AsyncPure_A @85" off.txt
test "$(grep -c "FAIL AsyncPure_A" off.txt)" -eq 3
test "$(grep -c "FAIL ReconvDis_A" off.txt)" -eq 1
! grep -q "FAIL StableChg_A" off.txt
grep -q "DONE q=" off.txt
