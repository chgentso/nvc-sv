#!/bin/sh
set -e

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_VHDL_ENGINE NVC_VHDL_CORE_DUMP
unset NVC_SIM_THREADS NVC_SV_CORE_STATS

mkdir ref cand

(cd ref && nvc --std=2008 -a "$TESTDIR/regress/vhdl_svcore_drop2a1.vhd" \
  && nvc --std=2008 --vhdl-engine=off -e vhdl_svcore_drop2a1 \
  && nvc --std=2008 -r --exit-severity=failure vhdl_svcore_drop2a1 > out.txt 2> raw_err.txt \
  && { grep -v '^\*\* Debug:' raw_err.txt > err.txt || true; })

(cd cand && nvc --std=2008 -a "$TESTDIR/regress/vhdl_svcore_drop2a1.vhd" \
  && NVC_VHDL_CORE_DUMP=1 nvc --std=2008 --vhdl-engine=core -e vhdl_svcore_drop2a1 > elab.log 2>&1 \
  && grep -q 'VHDL-CORE: lowered .*U_DUT0 .*promotable=1' elab.log \
  && grep -q 'VHDL-CORE: lowered .*U_DUT1 .*promotable=1' elab.log \
  && NVC_SV_CORE_STATS=1 nvc --std=2008 -r --threads=1 --exit-severity=failure vhdl_svcore_drop2a1 \
     > raw_t1.txt 2> raw_err_t1.txt \
  && { grep -v '^SVCORE-' raw_t1.txt > out_t1.txt || true; } \
  && { grep -v '^\*\* Debug:' raw_err_t1.txt > err_t1.txt || true; } \
  && grep -q 'SVCORE-VHDL: promoted=[1-9]' raw_t1.txt \
  && NVC_SV_CORE_STATS=1 nvc --std=2008 -r --threads=4 --exit-severity=failure vhdl_svcore_drop2a1 \
     > raw_t4.txt 2> raw_err_t4.txt \
  && { grep -v '^SVCORE-' raw_t4.txt > out_t4.txt || true; } \
  && { grep -v '^\*\* Debug:' raw_err_t4.txt > err_t4.txt || true; } \
  && grep -q 'SVCORE-VHDL: promoted=[1-9]' raw_t4.txt)

diff -u ref/out.txt cand/out_t1.txt
diff -u ref/err.txt cand/err_t1.txt
diff -u ref/out.txt cand/out_t4.txt
diff -u ref/err.txt cand/err_t4.txt
grep -q 'PASS vhdl_svcore_drop2a1' cand/err_t1.txt
