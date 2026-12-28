set -e

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_VHDL_ENGINE NVC_VHDL_CORE_DUMP
unset NVC_SIM_THREADS

nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_ops1.vhd

# Reference run with VHDL core engine disabled (T5 div-by-zero emits Error -> rc=1)
nvc --std=2008 --vhdl-engine=off -e vhdl_svcore_ops1
ref_rc=0
nvc --std=2008 -r vhdl_svcore_ops1 > ref_out.txt 2> raw_ref_err.txt || ref_rc=$?
grep -v '^\*\* Debug:' raw_ref_err.txt > ref_err.txt

# Run with islands
nvc --std=2008 --vhdl-engine=islands -e vhdl_svcore_ops1
isl_rc=0
nvc --std=2008 -r vhdl_svcore_ops1 > isl_out.txt 2> raw_isl_err.txt || isl_rc=$?
grep -v '^\*\* Debug:' raw_isl_err.txt > isl_err.txt
test "$ref_rc" -eq "$isl_rc"
diff -u ref_out.txt isl_out.txt
diff -u ref_err.txt isl_err.txt

# Run with --vhdl-engine=core and verify lowering + exact parity (including T5 div-by-zero demote!)
NVC_VHDL_CORE_DUMP=1 nvc --std=2008 --vhdl-engine=core -e vhdl_svcore_ops1 > elab.log 2>&1
grep -q 'VHDL-CORE: lowered .*U_DUT' elab.log
core_rc=0
nvc --std=2008 -r vhdl_svcore_ops1 > core_out.txt 2> raw_core_err.txt || core_rc=$?
grep -v '^\*\* Debug:' raw_core_err.txt > core_err.txt
test "$ref_rc" -eq "$core_rc"
diff -u ref_out.txt core_out.txt
diff -u ref_err.txt core_err.txt

grep -q 'T1 mod=1 rem=-3 abs=7 rol=150 ror=105 sll=148 srl=41 div=-1' core_err.txt
grep -q 'T2 mod=-1 rem=3 abs=7 rol=105 ror=150 sll=41 srl=148 div=-1' core_err.txt
grep -q 'T3 mod=-3 rem=-3 abs=7 rol=165 ror=165 sll=165 srl=165 div=1' core_err.txt
grep -q 'T4 mod=3 rem=3 abs=7 rol=75 ror=210 sll=0 srl=0 div=1' core_err.txt
grep -q 'NUMERIC_STD.DIVMOD: DIV, MOD, or REM by zero' core_err.txt
grep -q 'DONE' core_err.txt
