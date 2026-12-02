set -xe

# Verify cross-island direct-linked signal value-sync on R-cone hit and
# for-generate report processes sharing one orig_stmt, under islands,
# NVC_CHECKER_VERIFY=1, and VCD dump.

SV=$TESTDIR/regress/vlog_island_report6.sv

strip_noise() {
  sed -e '/^\*\* Debug: /d' \
      -e 's/\(ns\|ps\|fs\)+[0-9]*:/\1:/g' "$1" > "$2"
}

strip_date() {
  sed '/^\$date/,/^\$end/d' "$1" > "$2"
}

nvc --work=woff -a "$SV" -e --rtl-islands=off vlog_island_report6
nvc --work=woff -r --wave=off.vcd --format=vcd vlog_island_report6 > off.raw 2>&1
strip_noise off.raw off.txt
strip_date off.vcd off.vcd.norm

nvc --work=wisl -a "$SV" -e --sv-engine=islands --dump-islands vlog_island_report6 > dump.txt 2>&1
grep -q "ISLAND 0: .*report=5" dump.txt

nvc --work=wisl -r vlog_island_report6 > isl.raw 2>&1
strip_noise isl.raw isl.txt
diff -u off.txt isl.txt

NVC_CHECKER_VERIFY=1 nvc --work=wisl -r vlog_island_report6 > ver.raw 2>&1
strip_noise ver.raw ver.txt
diff -u off.txt ver.txt

nvc --work=wisl -r --wave=isl.vcd --format=vcd vlog_island_report6 > wav.raw 2>&1
strip_noise wav.raw wav.txt
strip_date isl.vcd isl.vcd.norm
diff -u off.txt wav.txt
diff -u off.vcd.norm isl.vcd.norm

grep -q "DIRECT_HIT bus=b5" off.txt
grep -q "DIRECT_HIT bus=bf" off.txt
grep -q "LANE\[3\] bus=bf" off.txt
