set -xe

# --2state=islands: a process the RTL islands leave to the kernel computes
# with two-state values as in the SV engine (vlog_2state_isl4.sv)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
     -e '^SVSIM' || true
}

for e in "isl:--sv-engine=islands" "sv:--sv-engine=fast"; do
  w=${e%%:*}
  nvc --work=w$w -a $TESTDIR/regress/vlog_2state_isl4.sv \
      -e ${e#*:} --2state vlog_2state_isl4 -r 2>&1 | nodebug > $w.txt
  diff -u $TESTDIR/regress/gold/vlog_2state_isl4.txt $w.txt
done
