set -e

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_VHDL_ENGINE NVC_VHDL_CORE_DUMP
unset NVC_SV_CORE_DUMP NVC_SIM_THREADS NVC_THREADS

nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_ops2.vhd

# Reference run (baseline --vhdl-engine=off)
nvc --std=2008 --vhdl-engine=off -e vhdl_svcore_ops2
ref_rc=0
nvc --std=2008 -r vhdl_svcore_ops2 > ref_out.txt 2> raw_ref_err.txt || ref_rc=$?
grep -v '^\*\* Debug:' raw_ref_err.txt > ref_err.txt

# Core run with NVC_SV_CORE_DUMP=1 and NVC_VHDL_CORE_DUMP=1
NVC_SV_CORE_DUMP=1 NVC_VHDL_CORE_DUMP=1 \
  nvc --std=2008 --vhdl-engine=core -e vhdl_svcore_ops2 > elab.log 2>&1
grep -q 'VHDL-CORE: lowered .*U_DUT' elab.log
grep -q 'SVCORE-SCHED: 1/1 regions ok' elab.log

core_rc=0
nvc --std=2008 -r vhdl_svcore_ops2 --stats > core_out.txt 2> raw_core_err.txt || core_rc=$?
grep -v '^\*\* Debug:' raw_core_err.txt > core_err.txt
test "$ref_rc" -eq "$core_rc"
grep -q 'SVCORE-VHDL: promoted=1 demoted=1' core_out.txt
grep -v -E '^(SVCORE-|SVSIM-AUTO:)' core_out.txt | diff -u ref_out.txt -
grep -v '^\*\* Note: setup:' core_err.txt > core_err_ns.txt
grep -v '^\*\* Note: setup:' ref_err.txt > ref_err_ns.txt
diff -u ref_err_ns.txt core_err_ns.txt

# Verify MT path (NVC_THREADS=4) produces identical results
mt_rc=0
NVC_THREADS=4 nvc --std=2008 -r vhdl_svcore_ops2 > mt_out.txt 2> raw_mt_err.txt || mt_rc=$?
grep -v '^\*\* Debug:' raw_mt_err.txt > mt_err.txt
test "$ref_rc" -eq "$mt_rc"
diff -u ref_out.txt mt_out.txt
diff -u ref_err.txt mt_err.txt

grep -q 'T1 udiv=20 umod=0 d256=0 wmod=6 usra=32 bsla=00000111 sib=19' core_err.txt
grep -q 'T2 udiv=0 umod=200 sib=34' core_err.txt
grep -q 'T3 sib=51' core_err.txt
grep -q 'DIV, MOD, or REM by zero' core_err.txt
grep -q 'DONE' core_err.txt
