set -xe

# Verify M6a feature 2: hoisted edge* wire deduplication and island fusion.

SV=$TESTDIR/regress/vlog_sva_m6_2.sv

strip_noise() {
  sed -e '/^\*\* Debug: /d' \
      -e 's/\(ns\|ps\|fs\)+[0-9]*:/\1:/g' "$1" > "$2"
}

nvc --work=woff -a "$SV" -e --rtl-islands=off vlog_sva_m6_2
nvc --work=woff -r --wave=off.vcd --format=vcd vlog_sva_m6_2 > off.raw 2>&1
strip_noise off.raw off.txt

nvc --work=wisl -a "$SV" -e --sv-engine=islands --dump-islands vlog_sva_m6_2 > dump.txt 2>&1

# All 4 @(posedge !clk) occurrences in dut_edge must deduplicate to 1 fused assign
grep -q "ISLAND_MODULE dut_edge.*procs=1/.*ccone=3" dump.txt
awk '/ISLAND_MODULE dut_edge /{f=1} f && /ccone_helpers=/{
  match($0, /ccone_helpers=[0-9]+/); ch=substr($0, RSTART+14, RLENGTH-14)+0
} f && /EJECTED_PROCS:/{
  match($0, /sva_helper=[0-9]+/); sh=substr($0, RSTART+11, RLENGTH-11)+0
  exit (ch == sh && ch > 0 ? 0 : 1)
}' dump.txt

nvc --work=wisl -r --wave=isl.vcd --format=vcd vlog_sva_m6_2 > isl.raw 2>&1
strip_noise isl.raw isl.txt
diff -u off.txt isl.txt

# Synthetic $edgeN nets must not leak into VCD dumps
! grep -q '\$edge' isl.vcd

NVC_CHECKER_VERIFY=1 nvc --work=wisl -r vlog_sva_m6_2 > ver.raw 2>&1
strip_noise ver.raw ver.txt
diff -u off.txt ver.txt

nvc --work=wfast -a "$SV" -e --sv-engine=fast vlog_sva_m6_2
nvc --work=wfast -r vlog_sva_m6_2 > fast.raw 2>&1
strip_noise fast.raw fast.txt
diff -u off.txt fast.txt

NVC_CHECKER_VERIFY=1 nvc --work=wfast -r vlog_sva_m6_2 > fver.raw 2>&1
strip_noise fver.raw fver.txt
diff -u off.txt fver.txt

grep -q "FAIL NegClk1_A" off.txt
grep -q "FAIL NegClk2_A" off.txt
grep -q "COV NegClk3_C" off.txt
grep -q "DONE" off.txt
