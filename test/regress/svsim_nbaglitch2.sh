set -xe

# Mutually exclusive if/else NBAs in a flip-flop cone do not re-arm via
# x_svsim_glitch after a toggle: steady cycles are skipped.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_nbaglitch2.sv \
    -e --rtl-islands=off svsim_nbaglitch2 -r 2>&1 | nodebug > off.txt
NVC_SVSIM_RTSTATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_nbaglitch2.sv \
    -e --sv-engine=fast svsim_nbaglitch2 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
diff -u $TESTDIR/regress/gold/svsim_nbaglitch2.txt off.txt
diff -u off.txt f.txt

# 13 clock edges total, only 3 input transitions (rst->0, d->1, d->0):
# at most 3 samples (the bug re-armed after each toggle -> 5+ samples).
samples=$(sed -n 's/.*samples=\([0-9]*\).*/\1/p' f.raw)
test -n "$samples"
test "$samples" -le 3
