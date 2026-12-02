set -xe

# Verify C-cone classification (--dump-islands) and identical concurrent SVA
# behaviour across --rtl-islands=off, --sv-engine=islands, --sv-engine=fast,
# and NVC_CHECKER_VERIFY=1.

SV=$TESTDIR/regress/vlog_sva_fast1.sv

strip_noise() {
  sed -e '/^\*\* Debug: /d' \
      -e 's/\(ns\|ps\|fs\)+[0-9]*:/\1:/g' "$1" > "$2"
}

nvc --work=woff -a "$SV" -e --rtl-islands=off vlog_sva_fast1
nvc --work=woff -r vlog_sva_fast1 > off.raw 2>&1
strip_noise off.raw off.txt

nvc --work=wisl -a "$SV" -e --sv-engine=islands --dump-islands vlog_sva_fast1 > dump.txt 2>&1
grep -q "ISLAND_MODULE sva_fast1_dut .*ccone=5 ccone_helpers=" dump.txt
grep -q "ISLAND 0: .*ccone=5 ccone_helpers=.* sampled=" dump.txt

nvc --work=wisl -r vlog_sva_fast1 > isl.raw 2>&1
strip_noise isl.raw isl.txt
diff -u off.txt isl.txt

NVC_CHECKER_VERIFY=1 nvc --work=wisl -r vlog_sva_fast1 > ver.raw 2>&1
strip_noise ver.raw ver.txt
diff -u off.txt ver.txt

nvc --work=wfast -a "$SV" -e --sv-engine=fast vlog_sva_fast1
nvc --work=wfast -r vlog_sva_fast1 > fast.raw 2>&1
strip_noise fast.raw fast.txt
diff -u off.txt fast.txt

NVC_CHECKER_VERIFY=1 nvc --work=wfast -r vlog_sva_fast1 > fast_ver.raw 2>&1
strip_noise fast_ver.raw fast_ver.txt
diff -u off.txt fast_ver.txt

grep -q "FAIL ImplOver" off.txt
grep -q "FAIL ImplNon" off.txt
grep -q "FAIL RosePast" off.txt
grep -q "FAIL KnownQ" off.txt
grep -q "COVER ReqGnt" off.txt
grep -q "DONE" off.txt
