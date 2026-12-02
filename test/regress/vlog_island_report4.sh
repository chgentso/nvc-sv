set -xe

# Verify unpublished internal signals synced pre-edge on R-cone hit, X/Z
# speculative 2-state deopt, create_seq ordering within a domain, dead guard,
# NVC_CHECKER_VERIFY=1, and VCD observer attach.

SV=$TESTDIR/regress/vlog_island_report4.sv

strip_noise() {
  sed -e '/^\*\* Debug: /d' \
      -e 's/\(ns\|ps\|fs\)+[0-9]*:/\1:/g' "$1" > "$2"
}

strip_date() {
  sed '/^\$date/,/^\$end/d' "$1" > "$2"
}

nvc --work=woff -a "$SV" -e --rtl-islands=off vlog_island_report4
nvc --work=woff -r --exit-severity=failure --wave=off.vcd --format=vcd vlog_island_report4 > off.raw 2>&1
strip_noise off.raw off.txt
strip_date off.vcd off.vcd.norm

nvc --work=wisl -a "$SV" -e --sv-engine=islands --dump-islands vlog_island_report4 > dump.txt 2>&1
grep -q "ISLAND 0: .*report=4 report_dead=1" dump.txt

NVC_ISLAND_SPEC=0 nvc --work=wisl -r --exit-severity=failure vlog_island_report4 > isl0.raw 2>&1
strip_noise isl0.raw isl0.txt
diff -u off.txt isl0.txt

NVC_ISLAND_SPEC=1 nvc --work=wisl -r --exit-severity=failure vlog_island_report4 > isl1.raw 2>&1
strip_noise isl1.raw isl1.txt
diff -u off.txt isl1.txt

NVC_CHECKER_VERIFY=1 nvc --work=wisl -r --exit-severity=failure vlog_island_report4 > ver.raw 2>&1
strip_noise ver.raw ver.txt
diff -u off.txt ver.txt

nvc --work=wisl -r --exit-severity=failure --wave=isl.vcd --format=vcd vlog_island_report4 > wav.raw 2>&1
strip_noise wav.raw wav.txt
strip_date isl.vcd isl.vcd.norm
diff -u off.txt wav.txt
diff -u off.vcd.norm isl.vcd.norm

grep -q "R1 hreg=17 hcomb=4d" off.txt
grep -q "R1 hreg=27 hcomb=7d" off.txt
grep -q "R2_ASSERT hreg=27 hcomb=7d" off.txt
grep -q "R3 hreg=27" off.txt
grep -q "R2_ASSERT hreg=xx hcomb=xx" off.txt
! grep -q "DEAD_NEVER_SEEN" off.txt
