#!/bin/sh
set -e

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_VHDL_ENGINE NVC_VHDL_CORE_DUMP
unset NVC_SIM_THREADS NVC_SV_CORE_STATS

mkdir ref core core_2s core_t4

# Reference (--vhdl-engine=off)
(cd ref && nvc --std=2008 -a "$TESTDIR/regress/vhdl_svcore_lrm_delta1.vhd" \
  && nvc --std=2008 --vhdl-engine=off -e vhdl_svcore_lrm_delta1 \
  && nvc --std=2008 -r --ieee-warnings=on --exit-severity=failure vhdl_svcore_lrm_delta1 \
     > out.txt 2> raw_err.txt \
  && { grep -v '^\*\* Debug:' raw_err.txt > err.txt || true; })

# Core (--vhdl-engine=core, default 9-state, --ieee-warnings=on)
(cd core && nvc --std=2008 -a "$TESTDIR/regress/vhdl_svcore_lrm_delta1.vhd" \
  && nvc --std=2008 --vhdl-engine=core -e vhdl_svcore_lrm_delta1 \
  && NVC_SV_CORE_STATS=1 NVC_SV_CORE_TRACE=1 nvc --std=2008 -r --ieee-warnings=on --exit-severity=failure vhdl_svcore_lrm_delta1 \
     > raw_out.txt 2> raw_err.txt \
  && { grep -v '^SVCORE-' raw_out.txt > out.txt || true; } \
  && { grep -v '^\*\* Debug:' raw_err.txt > err.txt || true; } \
  && grep -q 'SVCORE-VHDL: promoted=[1-9]' raw_out.txt \
  && grep -q 'SVCORE-BRIDGE: .*vhdl=[1-9]' raw_out.txt)

# Exact byte-for-byte parity after t=0 (including delta numbers!)
# Note: at t=0+0 IEEE 1076 allows arbitrary init order across processes,
# so compare t=0+0 lines sorted and t>0 lines byte-for-byte in exact order.
sort_t0() {
  python3 -c '
import sys, re
t0, rest = [], []
for line in sys.stdin:
    if re.search(r": 0(?:fs|ps|ns|us|ms|sec)\+0:", line):
        t0.append(line)
    else:
        rest.append(line)
sys.stdout.writelines(sorted(t0))
sys.stdout.writelines(rest)
'
}
sort_t0 < ref/err.txt > ref/err_cmp.txt
sort_t0 < core/err.txt > core/err_cmp.txt
diff -u ref/out.txt core/out.txt
diff -u ref/err_cmp.txt core/err_cmp.txt

# Verify SIB_EVAL fired exactly twice (t=0 + explicit sib3_in change; NO spurious wakeup on demote)
test "$(grep -c 'SIB_EVAL' ref/err.txt)" -eq 2
test "$(grep -c 'SIB_EVAL' core/err.txt)" -eq 2
grep -q 'PASS vhdl_svcore_lrm_delta1' core/err.txt

# Core + --2state=islands
(cd core_2s && nvc --std=2008 -a "$TESTDIR/regress/vhdl_svcore_lrm_delta1.vhd" \
  && nvc --std=2008 --vhdl-engine=core --2state=islands -e vhdl_svcore_lrm_delta1 \
  && nvc --std=2008 -r --ieee-warnings=off --exit-severity=failure vhdl_svcore_lrm_delta1 \
     > out.txt 2> err.txt \
  && grep -q 'PASS vhdl_svcore_lrm_delta1' err.txt)

# Core + NVC_THREADS=4 (SVCORE-MT safety)
(cd core_t4 && nvc --std=2008 -a "$TESTDIR/regress/vhdl_svcore_lrm_delta1.vhd" \
  && nvc --std=2008 --vhdl-engine=core -e vhdl_svcore_lrm_delta1 \
  && NVC_THREADS=4 nvc --std=2008 -r --ieee-warnings=on --exit-severity=failure vhdl_svcore_lrm_delta1 \
     > raw_out.txt 2> raw_err.txt \
  && { grep -v '^SVCORE-' raw_out.txt > out.txt || true; } \
  && { grep -v '^\*\* Debug:' raw_err.txt > err.txt || true; })

sort_t0 < core_t4/err.txt > core_t4/err_cmp.txt
diff -u ref/out.txt core_t4/out.txt
diff -u ref/err_cmp.txt core_t4/err_cmp.txt
grep -q 'PASS vhdl_svcore_lrm_delta1' core_t4/err.txt
