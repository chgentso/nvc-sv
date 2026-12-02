set -xe

# Verify M5a disable iff (engine-handled and kernel $disable_watch sticky
# inter-clock async pulses), $assertkill/$assertcontrol, and cover properties.

SV=$TESTDIR/regress/vlog_sva_fast4.sv

strip_noise() {
  sed -e '/^\*\* Debug: /d' \
      -e 's/\(ns\|ps\|fs\)+[0-9]*:/\1:/g' "$1" > "$2"
}

nvc --work=woff -a "$SV" -e --rtl-islands=off vlog_sva_fast4
nvc --work=woff -r vlog_sva_fast4 > off.raw 2>&1
strip_noise off.raw off.txt

nvc --work=wisl -a "$SV" -e --sv-engine=islands --dump-islands vlog_sva_fast4 > dump.txt 2>&1
grep -q "ISLAND_MODULE sva_fast4_dut .*ccone=5 ccone_helpers=" dump.txt

nvc --work=wisl -r vlog_sva_fast4 > isl.raw 2>&1
strip_noise isl.raw isl.txt
diff -u off.txt isl.txt

NVC_CHECKER_VERIFY=1 nvc --work=wisl -r vlog_sva_fast4 > ver.raw 2>&1
strip_noise ver.raw ver.txt
diff -u off.txt ver.txt

grep -q "FAIL EngDis_A" off.txt
grep -q "FAIL CombDis_A" off.txt
grep -q "PASS CtrlPass_A" off.txt
grep -q "COVER CovAct_C" off.txt
grep -q "DONE" off.txt
