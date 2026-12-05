set -xe

# Chained 1-bit LUTs exercising V1_ONLY deferred arena writes, INLINE_MARK
# single-word fanout + sole FF arming, external $display reads, and X fallback.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_NO_SVSIM_LUT NVC_NO_SVSIM_FFLUT

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_lut2.v \
    -e --rtl-islands=off svsim_lut2 -r 2>&1 | nodebug > off.txt
nvc --work=wf -a $TESTDIR/regress/svsim_lut2.v \
    -e --sv-engine=fast svsim_lut2 -r 2>&1 | nodebug > f.txt

diff -u $TESTDIR/regress/gold/svsim_lut2.txt off.txt
diff -u off.txt f.txt
