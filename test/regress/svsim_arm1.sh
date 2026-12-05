set -xe

# Marks arm flip-flops with no branch on their armed state: a flop armed
# again before its edge counts once in its edge groups, a flop on both
# edges in both, and a flop that never samples is never counted; the
# values equal those of --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_NO_SVSIM_LUT NVC_NO_SVSIM_FFLUT

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_arm1.v \
    -e --rtl-islands=off svsim_arm1 -r 2>&1 | nodebug > off.txt
NVC_SVSIM_RTSTATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_arm1.v \
    -e --sv-engine=fast svsim_arm1 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
diff -u $TESTDIR/regress/gold/svsim_arm1.txt off.txt
diff -u off.txt f.txt

# The flops run in svsim and some samples are skipped (not armed)
grep -qE 'SVSIM-RT: ff=[1-9]' f.raw
grep -qE 'skipped=[1-9]' f.raw
