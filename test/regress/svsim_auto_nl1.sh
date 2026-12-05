set -xe

# --sv-engine=auto sends a subtree whose instances are mostly small leaf
# cells to svsim (with a lower threshold for this small netlist); the
# values equal those of --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_STATS
unset NVC_SV_AUTO_NL_CELLS NVC_SV_AUTO_NL_PCT

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
       -e '^SVSIM' || true
}

src=$TESTDIR/regress/svsim_auto_nl1.v

nvc --work=woff -a $src -e --rtl-islands=off svsim_auto_nl1 nl_gsr \
    -r svsim_auto_nl1 > off.raw 2>&1
nodebug < off.raw > off.txt
grep -q 't=76000 q=0100' off.txt

NVC_SVSIM_STATS=1 NVC_SV_AUTO_NL_CELLS=8 nvc --work=wa -a $src \
    -e --sv-engine=auto svsim_auto_nl1 nl_gsr -r svsim_auto_nl1 > a.raw 2>&1
nodebug < a.raw > a.txt
diff -u off.txt a.txt
grep -q '^SVSIM-AUTO: .*svsim_auto_nl1.dut .* -> svsim: netlist: 8 of 9 instances are leaf cells' a.raw
grep -q '^SVSIM: WA.NL_LUT4#0 svsim' a.raw

# Below the default threshold of leaf cells
NVC_SVSIM_STATS=1 nvc --work=wb -a $src \
    -e --sv-engine=auto svsim_auto_nl1 nl_gsr -r svsim_auto_nl1 > b.raw 2>&1
nodebug < b.raw > b.txt
diff -u off.txt b.txt
! grep -q 'netlist:' b.raw
