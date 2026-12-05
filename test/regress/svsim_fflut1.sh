set -xe

# Native 1-bit FF truth-table evaluator with fused constant-delay output:
# verify parity against --rtl-islands=off across hold/skip, X fallback,
# async clear, and synchronous reset.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_NO_SVSIM_FFLUT

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_fflut1.v \
    -e --rtl-islands=off svsim_fflut1 -r 2>&1 | nodebug > off.txt
NVC_SVSIM_RTSTATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_fflut1.v \
    -e --sv-engine=fast svsim_fflut1 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
diff -u $TESTDIR/regress/gold/svsim_fflut1.txt off.txt
diff -u off.txt f.txt

grep -qE 'ffluts=[1-9][0-9]*\(dly=[1-9][0-9]*\)' f.raw
grep -qE 'fflut_evals=[1-9]' f.raw
grep -qE 'fflut_skip=[1-9]' f.raw
