set -xe

SV=$TESTDIR/regress/svsim_report2.sv

strip_noise() {
  sed -e '/^\*\* Debug: /d' \
      -e 's/\(ns\|ps\|fs\)+[0-9]*:/\1:/g' "$1" > "$2"
}

nvc --work=woff -a "$SV" -e --rtl-islands=off svsim_report2
nvc --work=woff -r svsim_report2 > off.raw 2>&1
strip_noise off.raw off.txt

NVC_SVSIM_STATS=1 nvc --work=wfast -a "$SV" -e --sv-engine=fast svsim_report2 > elab.txt 2>&1
grep -q "SVSIM-DESC: WFAST.SVSIM_REP2_DUT#0 .*report=2 dead_report=0" elab.txt
! grep -q "SVSIM-DESC: WFAST.SVSIM_REP2_DUT#0 .*ejected:" elab.txt

nvc --work=wfast -r svsim_report2 > fast.raw 2>&1
strip_noise fast.raw fast.txt
diff -u off.txt fast.txt

NVC_CHECKER_VERIFY=1 nvc --work=wfast -r svsim_report2 > ver.raw 2>&1
strip_noise ver.raw ver.txt
diff -u off.txt ver.txt

# Persisted elab_mir path (including generate-body report proc)
nvc --work=wmir -a "$SV" -e --sv-engine=fast svsim_report2
nvc --work=wmir -r --stats svsim_report2 > mir.raw 2>&1
grep -q "elab_mir:yes" mir.raw
sed '/^\*\* Note: setup:/d' mir.raw > mir.clean
strip_noise mir.clean mir.txt
diff -u off.txt mir.txt

grep -q "GEN_CHK cnt=3" off.txt
grep -q "STOP_AT cnt=5" off.txt
! grep -q "FAIL_DID_NOT_FINISH" off.txt
grep -q "FINAL " off.txt
