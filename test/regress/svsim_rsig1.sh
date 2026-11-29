set -xe

# Initial values svsim reads from kernel signals at reset (svsim_rsig1.sv):
# memories of several element widths and ports on slices of wider
# vectors start as with --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_rsig1.sv \
    -e --rtl-islands=off svsim_rsig1 -r 2>&1 | nodebug > off.txt
nvc --work=wf -a $TESTDIR/regress/svsim_rsig1.sv -e --sv-engine=fast svsim_rsig1
nvc --work=wf -r svsim_rsig1 2>&1 | nodebug > f.txt

diff -u $TESTDIR/regress/gold/svsim_rsig1.txt off.txt
diff -u off.txt f.txt

