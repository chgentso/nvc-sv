set -e

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_VHDL_ENGINE NVC_VHDL_CORE_DUMP
unset NVC_SV_CORE_DUMP NVC_SIM_THREADS NVC_THREADS

nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_ast1.vhd

# Reference run (--vhdl-engine=off)
nvc --std=2008 --vhdl-engine=off -e vhdl_svcore_ast1
ref_rc=0
nvc --std=2008 -r vhdl_svcore_ast1 > ref_out.txt 2> raw_ref_err.txt || ref_rc=$?
grep -v '^\*\* Debug:' raw_ref_err.txt > ref_err.txt

# Islands run (--vhdl-engine=islands)
nvc --std=2008 --vhdl-engine=islands -e vhdl_svcore_ast1
isl_rc=0
nvc --std=2008 -r vhdl_svcore_ast1 > isl_out.txt 2> raw_isl_err.txt || isl_rc=$?
grep -v '^\*\* Debug:' raw_isl_err.txt > isl_err.txt
test "$ref_rc" -eq "$isl_rc"
diff -u ref_out.txt isl_out.txt
grep -v '^\*\* Note: setup:' ref_err.txt > ref_err_ns.txt
grep -v '^\*\* Note: setup:' isl_err.txt > isl_err_ns.txt
diff -u ref_err_ns.txt isl_err_ns.txt

# Core run (--vhdl-engine=core)
NVC_SV_CORE_DUMP=1 NVC_VHDL_CORE_DUMP=1 \
  nvc --std=2008 --vhdl-engine=core -e vhdl_svcore_ast1 > elab.log 2>&1
grep -q 'VHDL-CORE: lowered .*U_DUT .*promotable=1' elab.log
grep -q 'VHDL-CORE: lowered .*U_RMEM' elab.log

core_rc=0
nvc --std=2008 -r vhdl_svcore_ast1 --stats > core_out.txt 2> raw_core_err.txt || core_rc=$?
grep -v '^\*\* Debug:' raw_core_err.txt > core_err.txt
test "$ref_rc" -eq "$core_rc"
# Verify U_DUT actually promoted into VHDL_MODE_CORE and executed in svcore (P0-1)
grep -qE 'SVCORE-VHDL: promoted=[1-9]' core_out.txt
grep -v -E '^(SVCORE-|SVSIM-AUTO:)' core_out.txt | diff -u ref_out.txt -
grep -v '^\*\* Note: setup:' core_err.txt > core_err_ns.txt
diff -u ref_err_ns.txt core_err_ns.txt

# Check exact assert/report fired during Cycle 8 (including bit-select clk_vec(0) demote)
grep -q 'AST1_ASSERT_HIT' core_err.txt
grep -q 'AST1_REPORT_HIT' core_err.txt
grep -q 'AST1_BCLK_HIT' core_err.txt
