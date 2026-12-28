#!/bin/sh
set -e

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_VHDL_ENGINE NVC_VHDL_CORE_DUMP
unset NVC_SIM_THREADS NVC_SV_CORE_STATS

mkdir ref cand_on cand_off ref_ovf cand_ovf

# Reference (--vhdl-engine=off, DO_OVF=false)
(cd ref && nvc --std=2008 -a "$TESTDIR/regress/vhdl_svcore_lrm_numstd1.vhd" \
  && nvc --std=2008 --vhdl-engine=off -e vhdl_svcore_lrm_numstd1 \
  && nvc --std=2008 -r --ieee-warnings=on --exit-severity=failure vhdl_svcore_lrm_numstd1 \
     > out.txt 2> raw_err.txt \
  && { grep -v '^\*\* Debug:' raw_err.txt > err.txt || true; })

# Core with --ieee-warnings=on: exact stdout + stderr warning parity
(cd cand_on && nvc --std=2008 -a "$TESTDIR/regress/vhdl_svcore_lrm_numstd1.vhd" \
  && NVC_VHDL_CORE_DUMP=1 nvc --std=2008 --vhdl-engine=core -e vhdl_svcore_lrm_numstd1 > elab.log 2>&1 \
  && grep -q 'VHDL-CORE: lowered .*U_B2 .*promotable=1' elab.log \
  && grep -q 'VHDL-CORE: lowered .*U_CLEAN .*promotable=1' elab.log \
  && grep -q 'VHDL-CORE: lowered .*U_WARN .*promotable=1' elab.log \
  && grep -q 'VHDL-CORE: lowered .*U_SLA .*promotable=1' elab.log \
  && grep -q 'VHDL-CORE: lowered .*U_OVF .*promotable=1' elab.log \
  && NVC_SV_CORE_STATS=1 nvc --std=2008 -r --ieee-warnings=on --exit-severity=failure vhdl_svcore_lrm_numstd1 \
     > raw_out.txt 2> raw_err.txt \
  && { grep -v '^SVCORE-' raw_out.txt > out.txt || true; } \
  && { grep -v '^\*\* Debug:' raw_err.txt > err.txt || true; } \
  && grep -q 'SVCORE-VHDL: promoted=[1-9]' raw_out.txt \
  && grep -q 'NUMERIC_STD.TO_UNSIGNED: vector truncated' err.txt \
  && grep -q 'NUMERIC_STD."/": Quotient Truncated' err.txt \
  && grep -q 'P0_3_ZW_ASSERT' err.txt)

# Core with --ieee-warnings=off: U_WARN / U_B2 / U_SLA stay promoted with 0 demotions
(cd cand_off && nvc --std=2008 -a "$TESTDIR/regress/vhdl_svcore_lrm_numstd1.vhd" \
  && nvc --std=2008 --vhdl-engine=core -e vhdl_svcore_lrm_numstd1 \
  && NVC_SV_CORE_STATS=1 nvc --std=2008 -r --ieee-warnings=off --exit-severity=failure vhdl_svcore_lrm_numstd1 \
     > raw_out.txt 2> raw_err.txt \
  && { grep -v '^SVCORE-' raw_out.txt > out.txt || true; } \
  && grep -q 'SVCORE-VHDL: promoted=[1-9]' raw_out.txt \
  && grep -q 'SVCORE-VHDL: promoted=.* demoted=0 ' raw_out.txt)

diff -u ref/out.txt cand_on/out.txt
diff -u ref/err.txt cand_on/err.txt
diff -u ref/out.txt cand_off/out.txt
grep -q 'PASS vhdl_svcore_lrm_numstd1' cand_on/err.txt

# Overflow sub-test (DO_OVF=true): both ref and core fail with the same Fatal overflow
(cd ref_ovf && nvc --std=2008 -a "$TESTDIR/regress/vhdl_svcore_lrm_numstd1.vhd" \
  && nvc --std=2008 --vhdl-engine=off -e -gDO_OVF=true vhdl_svcore_lrm_numstd1 \
  && { nvc --std=2008 -r --ieee-warnings=on --exit-severity=failure vhdl_svcore_lrm_numstd1 \
       > out.txt 2> raw_err.txt; echo $? > rc.txt; } \
  && { grep -v '^\*\* Debug:' raw_err.txt > err.txt || true; })

(cd cand_ovf && nvc --std=2008 -a "$TESTDIR/regress/vhdl_svcore_lrm_numstd1.vhd" \
  && nvc --std=2008 --vhdl-engine=core -e -gDO_OVF=true vhdl_svcore_lrm_numstd1 \
  && { nvc --std=2008 -r --ieee-warnings=on --exit-severity=failure vhdl_svcore_lrm_numstd1 \
       > raw_out.txt 2> raw_err.txt; echo $? > rc.txt; } \
  && { grep -v '^\*\* Debug:' raw_err.txt > err.txt || true; })

test "$(cat ref_ovf/rc.txt)" -ne 0
test "$(cat cand_ovf/rc.txt)" -ne 0
diff -u ref_ovf/err.txt cand_ovf/err.txt
