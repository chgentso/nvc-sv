set -e

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_VHDL_ENGINE NVC_VHDL_CORE_DUMP
unset NVC_SIM_THREADS

mkdir ref auto cand

# Reference: plain kernel VHDL (exact 9-state)
(cd ref && nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_demote_p1.vhd \
  && nvc --std=2008 --rtl-islands=off --vhdl-engine=off \
    -e vhdl_svcore_demote_p1_tb \
  && nvc --std=2008 -r --stop-time=2us vhdl_svcore_demote_p1_tb > out.txt 2> err.txt)

# Auto mode
(cd auto && nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_demote_p1.vhd \
  && nvc --std=2008 --vhdl-engine=auto -e vhdl_svcore_demote_p1_tb \
  && nvc --std=2008 -r --stop-time=2us vhdl_svcore_demote_p1_tb > out.txt 2> err.txt)

# Explicit core mode (threads=1 and threads=4)
(cd cand && nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_demote_p1.vhd \
  && NVC_VHDL_CORE_DUMP=1 nvc --std=2008 --vhdl-engine=core \
    -e vhdl_svcore_demote_p1_tb > elab.log 2>&1 \
  && grep -q 'VHDL-CORE: lowered .*U_PURE_FF' elab.log \
  && grep -q 'VHDL-CORE: lowered .*U_CHAIN' elab.log \
  && grep -q 'VHDL-CORE: unpromotable .*U_PARTIAL.*partial sub-slice' elab.log \
  && NVC_SV_CORE_STATS=1 nvc --std=2008 -r --threads=1 --stop-time=2us vhdl_svcore_demote_p1_tb \
    > raw_t1.txt 2> err_t1.txt \
  && { grep -v '^SVCORE-' raw_t1.txt > out_t1.txt || true; } \
  && grep -q 'SVCORE-VHDL: promoted=[2-9]' raw_t1.txt \
  && grep -q 'demoted=[2-9]' raw_t1.txt \
  && NVC_SV_CORE_STATS=1 nvc --std=2008 -r --threads=4 --stop-time=2us vhdl_svcore_demote_p1_tb \
    > raw_t4.txt 2> err_t4.txt \
  && { grep -v '^SVCORE-' raw_t4.txt > out_t4.txt || true; })

diff -u ref/out.txt auto/out.txt
diff -u ref/err.txt auto/err.txt
diff -u ref/out.txt cand/out_t1.txt
diff -u ref/err.txt cand/err_t1.txt
diff -u ref/out.txt cand/out_t4.txt
diff -u ref/err.txt cand/err_t4.txt

grep -q 'FF qa=A5 qb=5A' cand/err_t1.txt
grep -q 'DONE' cand/err_t1.txt
