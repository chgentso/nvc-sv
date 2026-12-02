set -xe

# Verify C-cone edge cases: $assertoff/$asserton, reconvergent comb disable iff,
# strong sequence end-of-sim sva_finish, and $sampled-in-action kernel fallback.

SV=$TESTDIR/regress/vlog_sva_fast2.sv

strip_noise() {
  sed -e '/^\*\* Debug: /d' \
      -e 's/\(ns\|ps\|fs\)+[0-9]*:/\1:/g' "$1" > "$2"
}

nvc --work=woff -a "$SV" -e --rtl-islands=off vlog_sva_fast2
nvc --work=woff -r vlog_sva_fast2 > off.raw 2>&1
strip_noise off.raw off.txt

nvc --work=wisl -a "$SV" -e --sv-engine=islands --dump-islands vlog_sva_fast2 > dump.txt 2>&1
# 3 C-cones (Ctrl_A, CombDis_A, StrongEnd_A); KernSamp_A stays kernel
grep -q "ISLAND_MODULE sva_fast2_dut .*ccone=3 ccone_helpers=" dump.txt

nvc --work=wisl -r vlog_sva_fast2 > isl.raw 2>&1
strip_noise isl.raw isl.txt
diff -u off.txt isl.txt

NVC_CHECKER_VERIFY=1 nvc --work=wisl -r vlog_sva_fast2 > ver.raw 2>&1
strip_noise ver.raw ver.txt
diff -u off.txt ver.txt

nvc --work=wfast -a "$SV" -e --sv-engine=fast vlog_sva_fast2
nvc --work=wfast -r vlog_sva_fast2 > fast.raw 2>&1
strip_noise fast.raw fast.txt
diff -u off.txt fast.txt

NVC_CHECKER_VERIFY=1 nvc --work=wfast -r vlog_sva_fast2 > fast_ver.raw 2>&1
strip_noise fast_ver.raw fast_ver.txt
diff -u off.txt fast_ver.txt

grep -q "FAIL Ctrl_A" off.txt
grep -q "FAIL CombDis_A" off.txt
grep -q "FAIL StrongEnd_A" off.txt
grep -q "FAIL KernSamp_A" off.txt
grep -q "DONE" off.txt
