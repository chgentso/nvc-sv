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

# Reports from distinct always processes at the same time step have
# unspecified relative order (IEEE 1800 4.7); compare as a multiset of
# (message + trace) records while keeping exact timestamps and text.
norm_records() {
  awk '
    /^\*\* / { if (rec != "") print rec; rec = $0; next }
    /^[[:space:]]/ && rec != "" { rec = rec "\t" $0; next }
    { if (rec != "") { print rec; rec = "" } print }
    END { if (rec != "") print rec }
  ' "$1" | LC_ALL=C sort > "$2"
}

nvc --work=woff -a "$SV" -e --rtl-islands=off vlog_island_report2
nvc --work=woff -r --exit-severity=failure vlog_island_report2 > off.raw 2>&1
strip_noise off.raw off.txt
norm_records off.txt off.norm

nvc --work=wisl -a "$SV" -e --sv-engine=islands --dump-islands vlog_island_report2 > dump.txt 2>&1
grep -q "ISLAND 0: .*report=4" dump.txt
! grep -q "sva_kernel=" dump.txt

nvc --work=wisl -r --exit-severity=failure vlog_island_report2 > isl.raw 2>&1
strip_noise isl.raw isl.txt
norm_records isl.txt isl.norm
diff -u off.norm isl.norm

NVC_CHECKER_VERIFY=1 nvc --work=wisl -r --exit-severity=failure vlog_island_report2 > ver.raw 2>&1
strip_noise ver.raw ver.txt
norm_records ver.txt ver.norm
diff -u off.norm ver.norm

NVC_SVSIM_STATS=1 nvc --work=wfast -a "$SV" -e --sv-engine=fast vlog_island_report2 > fast_elab.txt 2>&1
grep -q "SVSIM-DESC: WFAST.REP2_DUT#0 .*report=4 dead_report=0" fast_elab.txt
! grep -q "SVSIM-DESC: WFAST.REP2_DUT#0 .*ejected:" fast_elab.txt

nvc --work=wfast -r --exit-severity=failure vlog_island_report2 > fast.raw 2>&1
strip_noise fast.raw fast.txt
norm_records fast.txt fast.norm
diff -u off.norm fast.norm

NVC_CHECKER_VERIFY=1 nvc --work=wfast -r --exit-severity=failure vlog_island_report2 > fast_ver.raw 2>&1
strip_noise fast_ver.raw fast_ver.txt
norm_records fast_ver.txt fast_ver.norm
diff -u off.norm fast_ver.norm

grep -q "A_RANGE a=12" off.txt
grep -q "EVEN a=2" off.txt
grep -q "ODD a=3" off.txt
grep -q "ASSUME_MAX a=15" off.txt
grep -q "DONE q=0" off.txt
