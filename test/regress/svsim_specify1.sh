set -xe

# A combinational module with module paths stays in the kernel whatever the
# engine (the delay of a path depends on the changes of its source inside a
# time step, see FORK.md), while an innocent sibling flip-flop stays in svsim,
# and the output equals that of --rtl-islands=off.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nvc --work=woff -a $TESTDIR/regress/svsim_specify1.v \
    -e --rtl-islands=off svsim_specify1 -r > off.txt 2>&1
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_specify1.v \
    -e --sv-engine=fast svsim_specify1 -r > f.raw 2>&1

grep -q '^PASSED' off.txt
grep -q '^PASSED' f.raw
! grep -q '^SVSIM-DESC: WF.SPF_AND#0 ' f.raw
grep -q '^SVSIM-DESC: WF.SPF_FF#0 ' f.raw
