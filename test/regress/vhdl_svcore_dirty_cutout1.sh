set -e

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_VHDL_ENGINE NVC_VHDL_CORE_DUMP
unset NVC_VHDL_NO_DIRTY_CUTOUT NVC_SIM_THREADS

mkdir cand ref

(cd ref && nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_dirty_cutout1.vhd \
  && nvc --std=2008 --rtl-islands=off --vhdl-engine=off \
    -e vhdl_svcore_dirty_cutout1 \
  && nvc --std=2008 -r --exit-severity=failure vhdl_svcore_dirty_cutout1 \
    > out.txt 2> err.txt)

(cd cand && nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_dirty_cutout1.vhd \
  && NVC_VHDL_CORE_DUMP=1 nvc --std=2008 --vhdl-engine=core \
    -e vhdl_svcore_dirty_cutout1 > elab.log 2>&1 \
  && grep -q 'VHDL-CORE: dirty cutout .*U_DIRTY' elab.log \
  && grep -q 'VHDL-CORE: lowered .*DUT (.*promotable=1' elab.log \
  && NVC_SV_CORE_STATS=1 nvc --std=2008 -r --threads=1 --exit-severity=failure \
    vhdl_svcore_dirty_cutout1 > raw_t1.txt 2> err_t1.txt \
  && { grep -v '^SVCORE-' raw_t1.txt > out_t1.txt || true; } \
  && grep -q 'SVCORE-VHDL: promoted=[1-9].*demoted=0.*regions_core=1' raw_t1.txt \
  && grep -q 'SVCORE-RT: regions=1 2s_share=100\.0%.*ff=(2s=[1-9].*active=[1-9]' raw_t1.txt \
  && NVC_SV_CORE_STATS=1 nvc --std=2008 -r --threads=4 --exit-severity=failure \
    vhdl_svcore_dirty_cutout1 > raw_t4.txt 2> err_t4.txt \
  && { grep -v '^SVCORE-' raw_t4.txt > out_t4.txt || true; } \
  && grep -q 'SVCORE-VHDL: promoted=[1-9].*demoted=0.*regions_core=1' raw_t4.txt \
  && nvc --std=2008 -r --wave=waves.fst --exit-severity=failure \
    vhdl_svcore_dirty_cutout1 > /dev/null 2> err_wave.txt \
  && test -s waves.fst)

diff -u ref/out.txt cand/out_t1.txt
diff -u ref/err.txt cand/err_t1.txt
diff -u ref/out.txt cand/out_t4.txt
diff -u ref/err.txt cand/err_t4.txt
diff -u ref/err.txt cand/err_wave.txt
grep -q 'PASS vhdl_svcore_dirty_cutout1' cand/err_t1.txt
