set -xe

# Verify $finish and $fatal inside clocked R-cones, async-reset + clocked
# report, final block post-NBA values, and NVC_CHECKER_VERIFY=1.

SV=$TESTDIR/regress/vlog_island_report5.sv

strip_noise() {
  sed -e '/^\*\* Debug: /d' \
      -e 's/\(ns\|ps\|fs\)+[0-9]*:/\1:/g' "$1" > "$2"
}

nvc --work=woff -a "$SV" -e --rtl-islands=off vlog_island_report5
nvc --work=wisl -a "$SV" -e --sv-engine=islands --dump-islands vlog_island_report5 > dump.txt 2>&1
grep -q "ISLAND 0: .*report=2" dump.txt

# 1. $finish path
nvc --work=woff -r vlog_island_report5 > off_fin.raw 2>&1
strip_noise off_fin.raw off_fin.txt

nvc --work=wisl -r vlog_island_report5 > isl_fin.raw 2>&1
strip_noise isl_fin.raw isl_fin.txt
diff -u off_fin.txt isl_fin.txt

NVC_CHECKER_VERIFY=1 nvc --work=wisl -r vlog_island_report5 > ver_fin.raw 2>&1
strip_noise ver_fin.raw ver_fin.txt
diff -u off_fin.txt ver_fin.txt

grep -q "ASYNC_RST" off_fin.txt
grep -q "HIT_AA cnt=02" off_fin.txt
grep -q "RCONE_FINISH cnt=03" off_fin.txt
grep -q "FINAL q=33" off_fin.txt
! grep -q "SHOULD_NOT_REACH" off_fin.txt

# 2. $fatal path (must exit non-zero with identical message)
set +e
nvc --work=woff -r vlog_island_report5 +fatal > off_fat.raw 2>&1
rc_off=$?
nvc --work=wisl -r vlog_island_report5 +fatal > isl_fat.raw 2>&1
rc_isl=$?
NVC_CHECKER_VERIFY=1 nvc --work=wisl -r vlog_island_report5 +fatal > ver_fat.raw 2>&1
rc_ver=$?
set -e

test "$rc_off" -ne 0
test "$rc_isl" -eq "$rc_off"
test "$rc_ver" -eq "$rc_off"

strip_noise off_fat.raw off_fat.txt
strip_noise isl_fat.raw isl_fat.txt
strip_noise ver_fat.raw ver_fat.txt
diff -u off_fat.txt isl_fat.txt
diff -u off_fat.txt ver_fat.txt
grep -q "RCONE_FATAL cnt=03" off_fat.txt
