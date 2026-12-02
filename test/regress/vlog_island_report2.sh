set -xe

# Verify clocked simple immediate assert/assume processes classify as
# IPROC_REPORT (not sva_kernel) and produce identical reports across
# --rtl-islands=off, --sv-engine=islands, --sv-engine=fast, and
# NVC_CHECKER_VERIFY=1.

SV=$TESTDIR/regress/vlog_island_report2.sv

strip_noise() {
  sed -e '/^\*\* Debug: /d' \
      -e 's/\(ns\|ps\|fs\)+[0-9]*:/\1:/g' "$1" > "$2"
}

nvc --work=woff -a "$SV" -e --rtl-islands=off vlog_island_report2
nvc --work=woff -r --exit-severity=failure vlog_island_report2 > off.raw 2>&1
strip_noise off.raw off.txt

nvc --work=wisl -a "$SV" -e --sv-engine=islands --dump-islands vlog_island_report2 > dump.txt 2>&1
grep -q "ISLAND 0: .*report=4" dump.txt
! grep -q "sva_kernel=" dump.txt

nvc --work=wisl -r --exit-severity=failure vlog_island_report2 > isl.raw 2>&1
strip_noise isl.raw isl.txt
diff -u off.txt isl.txt

NVC_CHECKER_VERIFY=1 nvc --work=wisl -r --exit-severity=failure vlog_island_report2 > ver.raw 2>&1
strip_noise ver.raw ver.txt
diff -u off.txt ver.txt

NVC_SVSIM_STATS=1 nvc --work=wfast -a "$SV" -e --sv-engine=fast vlog_island_report2 > fast_elab.txt 2>&1
grep -q "SVSIM-DESC: WFAST.REP2_DUT#0 .*report=4 dead_report=0" fast_elab.txt
! grep -q "SVSIM-DESC: WFAST.REP2_DUT#0 .*ejected:" fast_elab.txt

nvc --work=wfast -r --exit-severity=failure vlog_island_report2 > fast.raw 2>&1
strip_noise fast.raw fast.txt
# Concurrent always_ff @(posedge clk) vs @(posedge clk or negedge rst_n)
# processes firing at the same timestamp have unspecified relative order
# (svsim wakes them in create_seq/source order; kernel trigger order differs).
LC_ALL=C sort off.txt > off.sorted
LC_ALL=C sort fast.txt > fast.sorted
diff -u off.sorted fast.sorted

NVC_CHECKER_VERIFY=1 nvc --work=wfast -r --exit-severity=failure vlog_island_report2 > fast_ver.raw 2>&1
strip_noise fast_ver.raw fast_ver.txt
diff -u off.txt fast_ver.txt

grep -q "A_RANGE a=12" off.txt
grep -q "EVEN a=2" off.txt
grep -q "ODD a=3" off.txt
grep -q "ASSUME_MAX a=15" off.txt
grep -q "DONE q=0" off.txt
