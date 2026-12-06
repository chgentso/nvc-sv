set -xe

# --sv-engine=auto sends a subtree of strictly-flat medium cells (>24 stmts,
# so not small leaf cells) to svsim with default thresholds, and matches
# --rtl-islands=off and --sv-engine=fast exactly.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_STATS
unset NVC_SV_AUTO_NL_CELLS NVC_SV_AUTO_NL_PCT
unset NVC_SV_AUTO_MED_CELLS NVC_SV_AUTO_MED_PCT
unset NVC_SV_AUTO_MED_CELL_STMTS NVC_SV_AUTO_MED_CELL_BITS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
       -e '^SVSIM' || true
}

src=$TESTDIR/regress/svsim_auto_medcell1.sv

nvc --work=woff -a $src -e --rtl-islands=off svsim_auto_medcell1 \
    -r svsim_auto_medcell1 > off.raw 2>&1
nodebug < off.raw > off.txt
grep -q 'c=32 dout=' off.txt

# Default --sv-engine=auto selects svsim via the medium netlist rule
NVC_SVSIM_STATS=1 nvc --work=wa -a $src -e --sv-engine=auto svsim_auto_medcell1 \
    -r svsim_auto_medcell1 > auto.raw 2>&1
nodebug < auto.raw > auto.txt
diff -u off.txt auto.txt
grep -q '^SVSIM-AUTO: .*svsim_auto_medcell1\.dut .* -> svsim: medium netlist: 20 of 21 flat cells' auto.raw

# Forced --sv-engine=fast matches too
nvc --work=wf -a $src -e --sv-engine=fast svsim_auto_medcell1 \
    -r svsim_auto_medcell1 > fast.raw 2>&1
nodebug < fast.raw > fast.txt
diff -u off.txt fast.txt

# Above the cell-count threshold, the subtree stays in islands
NVC_SVSIM_STATS=1 NVC_SV_AUTO_MED_CELLS=25 nvc --work=wb -a $src \
    -e --sv-engine=auto svsim_auto_medcell1 -r svsim_auto_medcell1 > b.raw 2>&1
nodebug < b.raw > b.txt
diff -u off.txt b.txt
grep -q '^SVSIM-AUTO: .*svsim_auto_medcell1\.dut .* -> islands:' b.raw
