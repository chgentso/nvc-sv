set -xe

# Verify M6a feature 3: combinational R-cones (always_comb & always @(sig)).

SV=$TESTDIR/regress/vlog_sva_m6_3.sv

strip_noise() {
  sed -e '/^\*\* Debug: /d' \
      -e 's/\(ns\|ps\|fs\)+[0-9]*:/\1:/g' "$1" > "$2"
}

nvc --work=woff -a "$SV" -e --rtl-islands=off vlog_sva_m6_3
nvc --work=woff -r vlog_sva_m6_3 > off.raw 2>&1
strip_noise off.raw off.txt

nvc --work=wisl -a "$SV" -e --sv-engine=islands --dump-islands vlog_sva_m6_3 > dump.txt 2>&1

# All 7 processes (2 assigns + 5 comb reports) in dut_comb_rep must be absorbed
grep -q "ISLAND_MODULE dut_comb_rep.*procs=7/7 ejected_procs=0" dump.txt

nvc --work=wisl -r vlog_sva_m6_3 > isl.raw 2>&1
strip_noise isl.raw isl.txt
diff -u off.txt isl.txt

# Verify mode must pass with 0 mismatches (including transient glitch invariant)
NVC_CHECKER_VERIFY=1 nvc --work=wisl -r vlog_sva_m6_3 > ver.raw 2>&1
strip_noise ver.raw ver.txt
diff -u off.txt ver.txt

# Verify exact single firing (no duplicate re-fire on unrelated other_in toggle)
test "$(grep -c 'FAIL CombFirst_A' isl.txt)" -eq 1
test "$(grep -c 'FAIL CombSecond_A' isl.txt)" -eq 1
test "$(grep -c 'FAIL LevelBus_A' isl.txt)" -eq 1
grep -q "FAIL CombFirst_A @30 inv_a=1" isl.txt
grep -q "FAIL CombSecond_A @30 inv_a=1" isl.txt
grep -q "FAIL LevelBus_A @70 bus=01" isl.txt
grep -q "DONE" isl.txt
