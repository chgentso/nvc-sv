set -xe

# Verify dense 1-bit value mirror (val1) stays coherent across force/release
# and overlapping vector signals driving native LUT and FF evaluators.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_NO_SVSIM_LUT NVC_NO_SVSIM_FFLUT

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_fflut2.v \
    -e --rtl-islands=off svsim_fflut2 -r 2>&1 | nodebug > off.txt
nvc --work=wf -a $TESTDIR/regress/svsim_fflut2.v \
    -e --sv-engine=fast svsim_fflut2 -r 2>&1 | nodebug > f.txt

diff -u $TESTDIR/regress/gold/svsim_fflut2.txt off.txt
diff -u off.txt f.txt
