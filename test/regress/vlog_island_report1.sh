set -xe

# Verify R-cone classification (IPROC_REPORT), constant-false dead guard,
# SVA reason split (sva_helper / sva_kernel), unchanged output across
# --rtl-islands=off, --sv-engine=islands, --sv-engine=fast, and
# NVC_CHECKER_VERIFY=1.

SV=$TESTDIR/regress/vlog_island_report1.sv

strip_noise() {
  sed -e '/^\*\* Debug: /d' \
      -e 's/\(ns\|ps\|fs\)+[0-9]*:/\1:/g' "$1" > "$2"
}

nvc --work=woff -a "$SV" -e --rtl-islands=off vlog_island_report1
nvc --work=woff -r vlog_island_report1 > off.raw 2>&1
strip_noise off.raw off.txt

nvc --work=wisl -a "$SV" -e --sv-engine=islands --dump-islands vlog_island_report1 > dump.txt 2>&1
grep -q "ISLAND_MODULE rep1_dut .*report=2" dump.txt || grep -q "ISLAND 0: .*report=2 report_dead=1" dump.txt
grep -q "ISLAND 0: .*report=2 report_dead=1" dump.txt
grep -q "EJECTED_PROCS:.*sva_helper=" dump.txt
grep -q "EJECTED_PROCS:.*sva_kernel=1" dump.txt
grep -q "EJECTED_PROCS:.*syscall=1" dump.txt

nvc --work=wisl -r vlog_island_report1 > isl.raw 2>&1
strip_noise isl.raw isl.txt
diff -u off.txt isl.txt

NVC_CHECKER_VERIFY=1 nvc --work=wisl -r vlog_island_report1 > ver.raw 2>&1
strip_noise ver.raw ver.txt
diff -u off.txt ver.txt

NVC_SVSIM_STATS=1 nvc --work=wfast -a "$SV" -e --sv-engine=fast vlog_island_report1 > fast_elab.txt 2>&1
grep -q "SVSIM-DESC: WFAST.REP1_DUT#0 .*ccone=1 ccone_helper=4" fast_elab.txt
grep -q "SVSIM-DESC: WFAST.REP1_DUT#0 .*syscall=1" fast_elab.txt
grep -q "SVSIM-DESC: WFAST.REP1_DUT#0 .*report=1 dead_report=1" fast_elab.txt
! grep -q "SVSIM-DESC: WFAST.REP1_DUT#0 .*ejected:.*report=" fast_elab.txt
! grep -q "SVSIM-DESC: WFAST.REP1_DUT#0 .*ejected:.*sva_helper=" fast_elab.txt
! grep -q "SVSIM-DESC: WFAST.REP1_DUT#0 .*ejected:.*sva_kernel=" fast_elab.txt

nvc --work=wfast -r vlog_island_report1 > fast.raw 2>&1
strip_noise fast.raw fast.txt
diff -u off.txt fast.txt

NVC_CHECKER_VERIFY=1 nvc --work=wfast -r vlog_island_report1 > fast_ver.raw 2>&1
strip_noise fast_ver.raw fast_ver.txt
diff -u off.txt fast_ver.txt

grep -q "high_bit data=85" off.txt
grep -q "MIXED_WRITE data=ff" off.txt
grep -q "DONE q=80 q_mix=da" off.txt
! grep -q "NEVER_PRINTED" off.txt
