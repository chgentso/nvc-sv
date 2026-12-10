set -xe

# Hierarchical force and release (svsim_force3.sv) of a net in a chain of
# single-reader continuous assignments: the engines agree with the event
# driven kernel, with 2-state evaluation too.  The net is a force target, so
# svsim must not merge the chain through it (a reader merged into the
# writing cone is in no fan-out list and was not woken)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_UNMARKED

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_force3.sv \
    -e --rtl-islands=off svsim_force3 -r 2>&1 | nodebug > off.txt
diff -u $TESTDIR/regress/gold/svsim_force3.txt off.txt

for e in islands fast auto; do
  nvc --work=w$e -a $TESTDIR/regress/svsim_force3.sv \
      -e --sv-engine=$e svsim_force3 -r 2>&1 | nodebug > $e.txt
  diff -u off.txt $e.txt
  nvc --work=w2$e -a $TESTDIR/regress/svsim_force3.sv \
      -e --sv-engine=$e --2state=all svsim_force3 -r 2>&1 | nodebug > 2$e.txt
  diff -u off.txt 2$e.txt
done
