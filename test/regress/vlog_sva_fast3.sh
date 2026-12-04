set -xe

# Verify M5a C-cone history ($past/2, $rose, $fell, $stable, $changed),
# ##1/##2 sequences, unpublished internal signals, action-block read
# preservation, checker-only wrapper islands, and generate-body C-cones.

SV=$TESTDIR/regress/vlog_sva_fast3.sv

strip_noise() {
  sed -e '/^\*\* Debug: /d' \
      -e 's/\(ns\|ps\|fs\)+[0-9]*:/\1:/g' "$1" > "$2"
}

nvc --work=woff -a "$SV" -e --rtl-islands=off vlog_sva_fast3
nvc --work=woff -r vlog_sva_fast3 > off.raw 2>&1
strip_noise off.raw off.txt

nvc --work=wisl -a "$SV" -e --sv-engine=islands --dump-islands vlog_sva_fast3 > dump.txt 2>&1
grep -q "ISLAND_MODULE sva_fast3_wrap .*islands=1 .*ccone=1" dump.txt
grep -q "ISLAND_MODULE sva_fast3_dut .*ccone=" dump.txt

nvc --work=wisl -r vlog_sva_fast3 > isl.raw 2>&1
strip_noise isl.raw isl.txt
diff -u off.txt isl.txt

NVC_CHECKER_VERIFY=1 nvc --work=wisl -r vlog_sva_fast3 > ver.raw 2>&1
strip_noise ver.raw ver.txt
diff -u off.txt ver.txt

grep -q "FAIL Changed_A" off.txt
grep -q "FAIL Delay2_A" off.txt
grep -q "FAIL GenKnown_A" off.txt
grep -q "FAIL WrapKnown_A" off.txt
grep -q "DONE" off.txt

# Synthetic SVA helper vars ($sampled.*, $tick*, $disable*) must not leak into
# wave dumps or cause VCD diffs between ref and islands/svsim.
nvc --work=woff -r --wave=off.vcd --format=vcd vlog_sva_fast3 >/dev/null 2>&1
nvc --work=wisl -r --wave=isl.vcd --format=vcd vlog_sva_fast3 >/dev/null 2>&1
! grep -qE '\$(sampled\.|tick[0-9]|disable[0-9])' off.vcd
! grep -qE '\$(sampled\.|tick[0-9]|disable[0-9])' isl.vcd
# The $date header ticks over between the runs.
sed -i '/^\$date/,/^\$end/d' off.vcd isl.vcd
diff -u off.vcd isl.vcd
