set -xe

# A specify block without timing checks is not a process of the island
# analysis: --sv-engine=fast takes the whole cell, nothing stays in the
# kernel (no sva_kernel ejection), and the output equals that of
# --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nvc --work=woff -a $TESTDIR/regress/svsim_specify1.v \
    -e --rtl-islands=off svsim_specify1 -r > off.txt 2>&1
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_specify1.v \
    -e --sv-engine=fast svsim_specify1 -r > f.raw 2>&1

grep -q '^PASSED' off.txt
grep -q '^PASSED' f.raw
grep -q '^SVSIM-DESC: WF.SPF_AND#0 ' f.raw
grep -q '^SVSIM-DESC: WF.SPF_FF#0 ' f.raw
! grep -q 'sva_kernel' f.raw
