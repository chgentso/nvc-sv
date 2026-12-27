set -e

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_VHDL_ENGINE NVC_VHDL_CORE_DUMP
unset NVC_SIM_THREADS

mkdir cand ref

# Reference: plain kernel VHDL with islands and svcore off (exact 9-state)
(cd ref && nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_promote_demote1.vhd \
  && nvc --std=2008 --rtl-islands=off --vhdl-engine=off \
    -e vhdl_svcore_promote_demote1_tb \
  && nvc --std=2008 -r --stop-time=1us vhdl_svcore_promote_demote1_tb > out.txt 2> err.txt)

# Candidate: starts in Mode B, promotes after reset, demotes on X/Z/U, re-promotes
(cd cand && nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_promote_demote1.vhd \
  && NVC_VHDL_CORE_DUMP=1 nvc --std=2008 --vhdl-engine=core \
    -e vhdl_svcore_promote_demote1_tb > elab.log 2>&1 \
  && grep -q 'VHDL-CORE: lowered .*U_DUT' elab.log \
  && NVC_SV_CORE_STATS=1 nvc --std=2008 -r --threads=1 --stop-time=1us vhdl_svcore_promote_demote1_tb \
    > raw_t1.txt 2> err_t1.txt \
  && { grep -v '^SVCORE-' raw_t1.txt > out_t1.txt || true; } \
  && grep -q 'SVCORE-VHDL: promoted=[2-9]' raw_t1.txt \
  && grep -q 'demoted=[1-9]' raw_t1.txt \
  && grep -q 'mode=core' raw_t1.txt \
  && NVC_SV_CORE_STATS=1 nvc --std=2008 -r --threads=4 --stop-time=1us vhdl_svcore_promote_demote1_tb \
    > raw_t4.txt 2> err_t4.txt \
  && { grep -v '^SVCORE-' raw_t4.txt > out_t4.txt || true; } \
  && grep -q 'SVCORE-VHDL: promoted=[2-9]' raw_t4.txt \
  && grep -q 'demoted=[1-9]' raw_t4.txt)

diff -u ref/out.txt cand/out_t1.txt
diff -u ref/err.txt cand/err_t1.txt
diff -u ref/out.txt cand/out_t4.txt
diff -u ref/err.txt cand/err_t4.txt

grep -q 'INIT q=UUUUUUUU' cand/err_t1.txt
grep -q 'DONE' cand/err_t1.txt
