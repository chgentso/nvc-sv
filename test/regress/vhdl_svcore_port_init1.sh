set -e

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_VHDL_ENGINE NVC_VHDL_CORE_DUMP
unset NVC_SIM_THREADS

mkdir cand ref

(cd ref && nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_port_init1.vhd \
  && nvc --std=2008 --rtl-islands=off --vhdl-engine=off \
    -e vhdl_svcore_port_init1 \
  && nvc --std=2008 -r --exit-severity=failure vhdl_svcore_port_init1 \
    > out.txt 2> err.txt)

(cd cand && nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_port_init1.vhd \
  && NVC_VHDL_CORE_DUMP=1 nvc --std=2008 --vhdl-engine=core \
    -e vhdl_svcore_port_init1 > elab.log 2>&1 \
  && grep -q 'VHDL-CORE: lowered .*DUT_L (.*promotable=1' elab.log \
  && grep -q 'VHDL-CORE: unpromotable .*DUT_U: undriven STD_U net .*IN_U' elab.log \
  && grep -q 'VHDL-CORE: lowered .*DUT_U (.*promotable=0' elab.log \
  && NVC_SV_CORE_STATS=1 nvc --std=2008 -r --exit-severity=failure \
    vhdl_svcore_port_init1 > raw.txt 2> err.txt \
  && { grep -v '^SVCORE-' raw.txt > out.txt || true; } \
  && grep -q 'SVCORE-VHDL: promoted=[1-9].*demoted=0.*regions_core=1' raw.txt)

diff -u ref/out.txt cand/out.txt
diff -u ref/err.txt cand/err.txt
grep -q 'PASS vhdl_svcore_port_init1' cand/err.txt
