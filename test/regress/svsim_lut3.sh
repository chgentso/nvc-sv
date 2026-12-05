set -xe

# Tables of one to six inputs and flops with two or three next-state
# inputs, X on inputs now and then: the native table and flop evaluators
# gather all six input slots with no branch on the input count (unused
# slots read a known 0) and give the values of --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_NO_SVSIM_LUT NVC_NO_SVSIM_FFLUT

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_lut3.v \
    -e --rtl-islands=off svsim_lut3 -r 2>&1 | nodebug > off.txt
NVC_SVSIM_RTSTATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_lut3.v \
    -e --sv-engine=fast svsim_lut3 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
diff -u $TESTDIR/regress/gold/svsim_lut3.txt off.txt
diff -u off.txt f.txt

# The tables and the three flops run in the native evaluators
grep -qE ' luts=[6-9] lut_evals=[1-9]' f.raw
grep -qE 'ffluts=3\(dly=3\) fflut_evals=[1-9]' f.raw
