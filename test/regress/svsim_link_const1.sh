set -xe

# Constant literals and constant replications in V_CONCAT and standalone
# input port connections lower to svsim port links instead of kernel processes.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_link_const1.v \
    -e --rtl-islands=off svsim_link_const1 -r 2>&1 | nodebug > off.txt
NVC_SVSIM_RTSTATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_link_const1.v \
    -e --sv-engine=fast svsim_link_const1 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
diff -u $TESTDIR/regress/gold/svsim_link_const1.txt off.txt
diff -u off.txt f.txt
grep -qE 'links=[6-9]|links=[1-9][0-9]' f.raw
