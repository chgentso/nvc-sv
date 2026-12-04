set -xe

# --2state=islands is defined per net (vlog_2state_isl1.sv): the RTL islands,
# the SV engine and the kernel alone give the same output, also for the
# processes the SV engine leaves to the kernel

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
     -e '^SVSIM' || true
}

for e in "isl:--sv-engine=islands" "sv:--sv-engine=fast" \
         "off:--rtl-islands=off"; do
  w=${e%%:*}
  nvc --work=w$w -a $TESTDIR/regress/vlog_2state_isl1.sv \
      -e ${e#*:} --2state vlog_2state_isl1 -r 2>&1 | nodebug > $w.txt
  diff -u $TESTDIR/regress/gold/vlog_2state_isl1.txt $w.txt
done

# The same when the run reads the elaborated design from the library (the
# processes are lowered after the persisted instances are loaded)
for e in "sisl:--sv-engine=islands" "ssv:--sv-engine=fast" \
         "soff:--rtl-islands=off"; do
  w=${e%%:*}
  nvc --work=w$w -a $TESTDIR/regress/vlog_2state_isl1.sv \
      -e ${e#*:} --2state vlog_2state_isl1
  nvc --work=w$w -r vlog_2state_isl1 2>&1 | nodebug > $w.txt
  diff -u $TESTDIR/regress/gold/vlog_2state_isl1.txt $w.txt
done
