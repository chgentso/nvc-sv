set -e

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_VHDL_ENGINE NVC_VHDL_CORE_DUMP
unset NVC_SIM_THREADS

mkdir cand ref

# Reference: VHDL islands (exact 9-state semantics)
(cd ref && nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_u_prop1.vhd \
  && nvc --std=2008 --vhdl-engine=islands -e vhdl_svcore_u_prop1_tb \
  && nvc --std=2008 -r --stop-time=1us vhdl_svcore_u_prop1_tb > out.txt 2> err.txt)

# Candidate: VHDL svcore must stay in Mode B because s1 is unreset 'U'
(cd cand && nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_u_prop1.vhd \
  && NVC_VHDL_CORE_DUMP=1 nvc --std=2008 --vhdl-engine=core \
    -e vhdl_svcore_u_prop1_tb > elab.log 2>&1 \
  && grep -q 'VHDL-CORE: lowered .*U_DUT' elab.log \
  && NVC_SV_CORE_STATS=1 nvc --std=2008 -r --stop-time=1us vhdl_svcore_u_prop1_tb \
    > raw_out.txt 2> err.txt \
  && { grep -v '^SVCORE-' raw_out.txt > out.txt || true; } \
  && grep -q 'SVCORE-VHDL: promoted=0 demoted=0 mode=mode_b' raw_out.txt)

# The unreset FF and metavalue propagation must match the islands exactly
diff -u ref/out.txt cand/out.txt
diff -u ref/err.txt cand/err.txt

grep -q 'o0=UUUUUUU' cand/err.txt
grep -q 'NUMERIC_STD' cand/err.txt
grep -q 'DONE' cand/err.txt
