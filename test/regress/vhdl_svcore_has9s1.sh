set -e

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_VHDL_ENGINE NVC_VHDL_CORE_DUMP
unset NVC_SIM_THREADS

mkdir ref core wave2s dref dcore

# 1. Reference: plain VHDL kernel (exact 9-state)
(cd ref && nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_has9s1.vhd \
  && nvc --std=2008 --vhdl-engine=off -e vhdl_svcore_has9s1_tb \
  && nvc --std=2008 -r --wave=ref.fst --exit-severity=failure \
    vhdl_svcore_has9s1_tb > out.txt 2> err.txt)

# 2. Candidate: --vhdl-engine=core stays promoted with demoted=0 even with
#    perpetually-'U' FF, unwritten 'U' RAM rows, and unread Tier-B 'ZLH-' input
(cd core && nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_has9s1.vhd \
  && NVC_VHDL_CORE_DUMP=1 nvc --std=2008 --vhdl-engine=core \
    -e vhdl_svcore_has9s1_tb > elab.log 2>&1 \
  && grep -q 'VHDL-CORE: lowered .*U_DUT (.*promotable=1' elab.log \
  && NVC_SV_CORE_STATS=1 nvc --std=2008 -r --exit-severity=failure \
    vhdl_svcore_has9s1_tb > raw.txt 2> err.txt \
  && { grep -v '^SVCORE-' raw.txt > out.txt || true; } \
  && grep -q 'SVCORE-VHDL: promoted=1 demoted=0 mode=core .*regions_core=1' raw.txt \
  && NVC_SV_CORE_STATS=1 nvc --std=2008 -r --wave=core.fst --exit-severity=failure \
    vhdl_svcore_has9s1_tb > raw_w.txt 2> err_w.txt \
  && grep -q 'SVCORE-VHDL: promoted=1 demoted=0 mode=core .*regions_core=1' raw_w.txt \
  && test -s core.fst)

# 3. --2state=all activates VHDL_MODE_CORE directly at t=0
(cd wave2s && nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_has9s1.vhd \
  && nvc --std=2008 --vhdl-engine=core --2state=all \
    -e vhdl_svcore_has9s1_tb \
  && NVC_SV_CORE_STATS=1 nvc --std=2008 -r --exit-severity=failure \
    vhdl_svcore_has9s1_tb > raw_2s.txt 2> err_2s.txt \
  && grep -q 'SVCORE-VHDL: promoted=1 demoted=0 mode=core .*regions_core=1' raw_2s.txt \
  && grep -q 'SVCORE-RT: regions=1 2s_share=100\.0%' raw_2s.txt)

# 4. Reading a Tier-B held 'ZLH-' register demotes cleanly and preserves exact bytes
(cd dref && nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_has9s1.vhd \
  && nvc --std=2008 --vhdl-engine=off -e vhdl_svcore_has9s1_demote_tb \
  && nvc --std=2008 -r --exit-severity=failure \
    vhdl_svcore_has9s1_demote_tb > out.txt 2> err.txt)
(cd dcore && nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_has9s1.vhd \
  && nvc --std=2008 --vhdl-engine=core -e vhdl_svcore_has9s1_demote_tb \
  && NVC_SV_CORE_STATS=1 nvc --std=2008 -r --exit-severity=failure \
    vhdl_svcore_has9s1_demote_tb > raw.txt 2> err.txt \
  && { grep -v '^SVCORE-' raw.txt > out.txt || true; })

diff -u ref/out.txt core/out.txt
diff -u ref/err.txt core/err.txt
diff -u ref/err.txt core/err_w.txt
grep -q 'W2 .*ram=10100010 not=UUUU and=0U0U or=U1U1 xor=UUUU held=0101' core/err.txt
grep -q 'U64 .*ram=UUUUUUUU not=UUUU and=U0U0 or=1U1U xor=UUUU held=1010' core/err.txt
grep -q 'HEALED held=1001' core/err.txt
grep -q 'DONE' core/err.txt

diff -u dref/out.txt dcore/out.txt
diff -u dref/err.txt dcore/err.txt
grep -q 'MASKED held=0000' dcore/err.txt
grep -q 'EXACT held=ZLH-' dcore/err.txt
grep -q 'OVERW held=1001' dcore/err.txt
