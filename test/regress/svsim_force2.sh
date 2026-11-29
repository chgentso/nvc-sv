set -xe

# A forced clock net that its combinational writer keeps storing
# (svsim_force2.sv): the flip-flops it clocks see only the edges of the
# forced value, as with --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_force2.sv \
    -e --rtl-islands=off svsim_force2 -r 2>&1 | nodebug > off.txt
nvc --work=wf -a $TESTDIR/regress/svsim_force2.sv \
    -e --sv-engine=fast svsim_force2 -r 2>&1 | nodebug > f.txt

diff -u $TESTDIR/regress/gold/svsim_force2.txt off.txt
diff -u off.txt f.txt
