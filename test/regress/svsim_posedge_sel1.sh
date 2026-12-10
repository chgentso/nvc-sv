set -xe

# Constant bit-select, 1-bit part-select, and packed-struct member edge
# sensitivities across all engines (off, islands, auto, fast) and --2state=all,
# including separate -e / -r elaboration persistence.

unset NVC_SV_ENGINE NVC_ISLAND_FAST
export NVC_RTL_ISLANDS=hier

SV=$TESTDIR/regress/svsim_posedge_sel1.sv

# 4-state: off (reference), islands, auto, fast (separate -e / -r)
nvc --work=w_off     -a $SV -e --rtl-islands=off top
nvc --work=w_isl     -a $SV -e --sv-engine=islands top
nvc --work=w_auto    -a $SV -e --sv-engine=auto top
NVC_SVSIM_STATS=1 nvc --work=w_fast -a $SV -e --sv-engine=fast top > fast_elab.log 2>&1

# Confirm all 12 FF processes of dut stay in svsim with zero ejections
grep -q 'SVSIM: W_FAST\.DUT#0 svsim (12 cones)' fast_elab.log
if grep -q 'non_rtl_sensitivity' fast_elab.log; then
  cat fast_elab.log
  exit 1
fi

nvc --work=w_off  -r top | grep '^S' > out_off.txt
nvc --work=w_isl  -r top | grep '^S' > out_isl.txt
nvc --work=w_auto -r top | grep '^S' > out_auto.txt
nvc --work=w_fast -r top | grep '^S' > out_fast.txt

diff -u out_off.txt out_isl.txt
diff -u out_off.txt out_auto.txt
diff -u out_off.txt out_fast.txt

# 2-state (--2state=all): off vs islands vs fast
nvc --work=w2_off  -a -DTWO_STATE $SV -e --rtl-islands=off --2state=all top
nvc --work=w2_isl  -a -DTWO_STATE $SV -e --sv-engine=islands --2state=all top
nvc --work=w2_fast -a -DTWO_STATE $SV -e --sv-engine=fast --2state=all top

nvc --work=w2_off  -r top | grep '^S' > out2_off.txt
nvc --work=w2_isl  -r top | grep '^S' > out2_isl.txt
nvc --work=w2_fast -r top | grep '^S' > out2_fast.txt

diff -u out2_off.txt out2_isl.txt
diff -u out2_off.txt out2_fast.txt
