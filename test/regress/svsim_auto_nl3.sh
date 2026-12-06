set -xe

# A cell made of another small cell counts as a leaf cell of a netlist for
# --sv-engine=auto: both the wrapper and its core are cells, so the
# subtree goes to svsim, and the values equal those of --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_STATS
unset NVC_SV_AUTO_NL_CELLS NVC_SV_AUTO_NL_PCT NVC_SV_AUTO_NL_KERNEL

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
       -e '^SVSIM' || true
}

src=$TESTDIR/regress/svsim_auto_nl3.v

nvc --work=woff -a $src -e --rtl-islands=off svsim_auto_nl3 \
    -r svsim_auto_nl3 > off.raw 2>&1
nodebug < off.raw > off.txt
grep -q 'q=' off.txt

NVC_SVSIM_STATS=1 NVC_SV_AUTO_NL_CELLS=8 nvc --work=wa -a $src \
    -e --sv-engine=auto svsim_auto_nl3 -r svsim_auto_nl3 > a.raw 2>&1
nodebug < a.raw > a.txt
diff -u off.txt a.txt
grep -q 'svsim: netlist: 8 of 9 instances are leaf cells' a.raw
