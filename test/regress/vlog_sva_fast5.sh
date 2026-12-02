set -xe

# Verify M5a with direct-linked multi-island wires, speculative 2-state
# promotion + X-injection deopt, VCD wave dumping, and NVC_CHECKER_VERIFY=1.

SV=$TESTDIR/regress/vlog_sva_fast5.sv

strip_noise() {
  sed -e '/^\*\* Debug: /d' \
      -e 's/\(ns\|ps\|fs\)+[0-9]*:/\1:/g' "$1" > "$2"
}

nvc --work=woff -a "$SV" -e --rtl-islands=off vlog_sva_fast5
nvc --work=woff -r --wave=off.vcd --format=vcd vlog_sva_fast5 > off.raw 2>&1
strip_noise off.raw off.txt

nvc --work=wisl -a "$SV" -e --sv-engine=islands vlog_sva_fast5

# 1) Normal run with speculative 2-state enabled from t=0
NVC_ISLAND_SPEC_START=0 nvc --work=wisl -r vlog_sva_fast5 > isl.raw 2>&1
strip_noise isl.raw isl.txt
diff -u off.txt isl.txt

# 2) Run with VCD wave dump (observer attached to every signal)
nvc --work=wisl -r --wave=isl.vcd --format=vcd vlog_sva_fast5 > wave.raw 2>&1
strip_noise wave.raw wave.txt
diff -u off.txt wave.txt
test -s isl.vcd

# 3) Verify mode
NVC_CHECKER_VERIFY=1 nvc --work=wisl -r vlog_sva_fast5 > ver.raw 2>&1
strip_noise ver.raw ver.txt
diff -u off.txt ver.txt

grep -q "FAIL BusKnown_A" off.txt
grep -q "DONE" off.txt
