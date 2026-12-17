set -xe

# Verify M6a feature 1: broader disable_in_engine (multi-signal, multi-bit,
# async pulse, non-glitch NBA) and residual SVA helper elimination.

SV=$TESTDIR/regress/vlog_sva_m6_1.sv

strip_noise() {
  sed -e '/^\*\* Debug: /d' \
      -e 's/\(ns\|ps\|fs\)+[0-9]*:/\1:/g' "$1" > "$2"
}

nvc --work=woff -a "$SV" -e --rtl-islands=off vlog_sva_m6_1
nvc --work=woff -r vlog_sva_m6_1 > off.raw 2>&1
strip_noise off.raw off.txt

nvc --work=wisl -a "$SV" -e --sv-engine=islands --dump-islands vlog_sva_m6_1 > dump.txt 2>&1

# All 5 live C-cones in dut_dis must be claimed and all SVA helpers retired
grep -q "ISLAND_MODULE dut_dis.*ccone=5" dump.txt
awk '/ISLAND_MODULE dut_dis/{f=1} f && /ccone_helpers=/{
  match($0, /ccone_helpers=[0-9]+/); ch=substr($0, RSTART+14, RLENGTH-14)+0
} f && /EJECTED_PROCS:/{
  match($0, /sva_helper=[0-9]+/); sh=substr($0, RSTART+11, RLENGTH-11)+0
  exit (ch == sh && ch > 0 ? 0 : 1)
}' dump.txt

nvc --work=wisl -r vlog_sva_m6_1 > isl.raw 2>&1
strip_noise isl.raw isl.txt
diff -u off.txt isl.txt

NVC_CHECKER_VERIFY=1 nvc --work=wisl -r vlog_sva_m6_1 > ver.raw 2>&1
strip_noise ver.raw ver.txt
diff -u off.txt ver.txt

grep -q "FAIL MultiSig_A" off.txt
grep -q "FAIL MultiBit_A" off.txt
grep -q "FAIL GenAssert_A" off.txt
grep -q "FAIL SeqDis_A" off.txt
grep -q "FAIL NoGlitch_A" off.txt
grep -q "DONE" off.txt
