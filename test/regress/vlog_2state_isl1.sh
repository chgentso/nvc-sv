set -xe

# --2state=islands is defined per net (vlog_2state_isl1.sv): the RTL islands
# and the SV engine give the same output, also for the processes the SV
# engine leaves to the kernel; --rtl-islands=off has no two-state nets

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
     -e '^SVSIM' || true
}

for e in "isl:--sv-engine=islands" "sv:--sv-engine=fast"; do
  w=${e%%:*}
  nvc --work=w$w -a $TESTDIR/regress/vlog_2state_isl1.sv \
      -e ${e#*:} --2state vlog_2state_isl1 -r 2>&1 | nodebug > $w.txt
  diff -u $TESTDIR/regress/gold/vlog_2state_isl1.txt $w.txt
done

nvc --work=woff -a $TESTDIR/regress/vlog_2state_isl1.sv \
    -e --rtl-islands=off --2state vlog_2state_isl1 -r 2>&1 | nodebug > off.txt
grep -q '^q=xxxxxxxx$' off.txt
