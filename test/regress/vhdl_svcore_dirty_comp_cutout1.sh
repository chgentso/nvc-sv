set -e

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_VHDL_ENGINE NVC_VHDL_CORE_DUMP
unset NVC_VHDL_DIRTY_CUTOUT NVC_SIM_THREADS

mkdir cand cand_cut ref

(cd ref && nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_dirty_comp_cutout1.vhd \
  && nvc --std=2008 --rtl-islands=off --vhdl-engine=off \
    -e vhdl_svcore_dirty_comp_cutout1 \
  && nvc --std=2008 -r --exit-severity=failure vhdl_svcore_dirty_comp_cutout1 \
    > out.txt 2> err.txt)

# Default (Phase 3): dirty child is absorbed whole without a cutout
(cd cand && nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_dirty_comp_cutout1.vhd \
  && NVC_VHDL_CORE_DUMP=1 nvc --std=2008 --vhdl-engine=core \
    -e vhdl_svcore_dirty_comp_cutout1 > elab.log 2>&1 \
  && ! grep -q 'VHDL-CORE: dirty cutout' elab.log \
  && grep -q 'VHDL-CORE: lowered .*DUT (blocks=3.*promotable=1' elab.log \
  && NVC_SV_CORE_STATS=1 nvc --std=2008 -r --exit-severity=failure \
    vhdl_svcore_dirty_comp_cutout1 > raw.txt 2> err.txt \
  && { grep -v '^SVCORE-' raw.txt > out.txt || true; } \
  && grep -q 'SVCORE-VHDL: promoted=[1-9].*demoted=0.*regions_core=1' raw.txt)

# Opt-in legacy dirty cutout via NVC_VHDL_DIRTY_CUTOUT=1
(cd cand_cut && nvc --std=2008 -a $TESTDIR/regress/vhdl_svcore_dirty_comp_cutout1.vhd \
  && NVC_VHDL_DIRTY_CUTOUT=1 NVC_VHDL_CORE_DUMP=1 nvc --std=2008 --vhdl-engine=core \
    -e vhdl_svcore_dirty_comp_cutout1 > elab.log 2>&1 \
  && grep -q 'VHDL-CORE: dirty cutout .*U_DIRTY_COMP' elab.log \
  && grep -q 'VHDL-CORE: lowered .*DUT (.*promotable=1' elab.log \
  && NVC_SV_CORE_STATS=1 nvc --std=2008 -r --exit-severity=failure \
    vhdl_svcore_dirty_comp_cutout1 > raw.txt 2> err.txt \
  && { grep -v '^SVCORE-' raw.txt > out.txt || true; } \
  && grep -q 'SVCORE-VHDL: promoted=[1-9].*demoted=0.*regions_core=1' raw.txt)

diff -u ref/out.txt cand/out.txt
diff -u ref/err.txt cand/err.txt
diff -u ref/out.txt cand_cut/out.txt
diff -u ref/err.txt cand_cut/err.txt
grep -q 'PASS vhdl_svcore_dirty_comp_cutout1' cand/err.txt
