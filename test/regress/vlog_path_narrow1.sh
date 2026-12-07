set -xe

# Narrower structure-triggered path kernel rule:
# - Registered-output path cell (USE_REG=1) and innocent sibling stay in svsim
# - Combinational path cell stays in the kernel
# - FFs clocked/async-reset by a glitching kernel combinational cone match
#   --rtl-islands=off across default and --sv-engine=fast.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nvc --work=wo -a $TESTDIR/regress/vlog_path_narrow1.sv \
    -e --rtl-islands=off vlog_path_narrow1 -r > o.raw 2>&1
nvc --work=wd -a $TESTDIR/regress/vlog_path_narrow1.sv \
    -e vlog_path_narrow1 -r > d.raw 2>&1
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/vlog_path_narrow1.sv \
    -e --sv-engine=fast vlog_path_narrow1 -r > f.raw 2>&1

grep -E '^[0-9]+\.[0-9]+ ' o.raw > o.txt
grep -E '^[0-9]+\.[0-9]+ ' d.raw > d.txt
grep -E '^[0-9]+\.[0-9]+ ' f.raw > f.txt

diff -u o.txt d.txt
diff -u o.txt f.txt

# Registered-output path cell, innocent sibling, and glitch-clocked/reset FFs
# stay in svsim; combinational path cell stays in the kernel.
grep -q '^SVSIM-DESC: WF.NP_REG_CELL#0 ' f.raw
grep -q '^SVSIM-DESC: WF.NP_SIBLING_COMB#0 ' f.raw
grep -q '^SVSIM-DESC: WF.NP_FF_ARST#0 ' f.raw
grep -q '^SVSIM-DESC: WF.NP_FF_GCLK#0 ' f.raw
! grep -q '^SVSIM-DESC: WF.NP_COMB_PATH#0 ' f.raw
