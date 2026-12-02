set -xe

# Verify casez/unique-case/local-var report processes classify as IPROC_REPORT,
# $monitor remains syscall, and outputs match across off, islands, fast, and
# NVC_CHECKER_VERIFY=1.

SV=$TESTDIR/regress/vlog_island_report3.sv

strip_noise() {
  sed -e '/^\*\* Debug: /d' \
      -e 's/\(ns\|ps\|fs\)+[0-9]*:/\1:/g' "$1" > "$2"
}

nvc --work=woff -a "$SV" -e --rtl-islands=off vlog_island_report3
nvc --work=woff -r vlog_island_report3 > off.raw 2>&1
strip_noise off.raw off.txt

nvc --work=wisl -a "$SV" -e --sv-engine=islands --dump-islands vlog_island_report3 > dump.txt 2>&1
grep -q "ISLAND 0: .*report=2" dump.txt
grep -qE "EJECTED_PROCS:.*syscall=[1-9]" dump.txt

nvc --work=wisl -r vlog_island_report3 > isl.raw 2>&1
strip_noise isl.raw isl.txt
diff -u off.txt isl.txt

NVC_CHECKER_VERIFY=1 nvc --work=wisl -r vlog_island_report3 > ver.raw 2>&1
strip_noise ver.raw ver.txt
diff -u off.txt ver.txt

NVC_SVSIM_STATS=1 nvc --work=wfast -a "$SV" -e --sv-engine=fast vlog_island_report3 > fast_elab.txt 2>&1
grep -qE "SVSIM-DESC: WFAST.REP3_DUT#0 .*report=2 dead_report=0 .*ejected:syscall=[1-9][0-9]*$" fast_elab.txt

nvc --work=wfast -r vlog_island_report3 > fast.raw 2>&1
strip_noise fast.raw fast.txt
diff -u off.txt fast.txt

NVC_CHECKER_VERIFY=1 nvc --work=wfast -r vlog_island_report3 > fast_ver.raw 2>&1
strip_noise fast_ver.raw fast_ver.txt
diff -u off.txt fast_ver.txt

grep -q "OP_HIGH op=101 val=a" off.txt
grep -q "OP2_ZERO" off.txt
grep -q "U1_BIG val=12" off.txt
grep -q "unique case violation" off.txt
grep -q "DONE q=a" off.txt
