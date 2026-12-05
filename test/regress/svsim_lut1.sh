set -xe

# Native 1-bit table/LUT evaluation in svsim matches --rtl-islands=off on
# 2-state inputs, X/Z fallback, force/release, and zero-width pulse rejection.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_NO_SVSIM_LUT

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_lut1.v \
    -e --rtl-islands=off svsim_lut1 -r 2>&1 | nodebug > off.txt
NVC_SVSIM_RTSTATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_lut1.v \
    -e --sv-engine=fast svsim_lut1 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
diff -u $TESTDIR/regress/gold/svsim_lut1.txt off.txt
diff -u off.txt f.txt

# Native LUT table evaluator ran on the 6-input cells
grep -q "^SVSIM-RT: .*luts=[1-9].*lut_evals=[1-9]" f.raw
