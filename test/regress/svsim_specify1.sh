set -xe

# Timing checks with a zero limit are not a process of the island analysis:
# --sv-engine=fast takes the whole cell and the output equals that of
# --rtl-islands=off.  The module paths of a cell are followed by a process
# of the instance, which is the only part of spf_and that stays in the
# kernel.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nvc --work=woff -a $TESTDIR/regress/svsim_specify1.v \
    -e --rtl-islands=off svsim_specify1 -r > off.txt 2>&1
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_specify1.v \
    -e --sv-engine=fast svsim_specify1 -r > f.raw 2>&1

grep -q '^PASSED' off.txt
grep -q '^PASSED' f.raw
grep -q '^SVSIM-DESC: WF.SPF_AND#0 ' f.raw
grep -q '^SVSIM-DESC: WF.SPF_FF#0 ' f.raw
grep '^SVSIM-DESC: WF.SPF_AND#0 ' f.raw | grep -q 'cones=1'
! grep '^SVSIM-DESC: WF.SPF_FF#0 ' f.raw | grep -q 'ejected'
