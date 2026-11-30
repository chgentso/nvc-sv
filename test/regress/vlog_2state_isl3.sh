set -xe

# --2state=islands: generate-block assignments the RTL islands leave to the
# kernel are two-state as in the SV engine (vlog_2state_isl3.sv)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
     -e '^SVSIM' || true
}

for e in "isl:--sv-engine=islands" "sv:--sv-engine=fast"; do
  w=${e%%:*}
  nvc --work=w$w -a $TESTDIR/regress/vlog_2state_isl3.sv \
      -e ${e#*:} --2state vlog_2state_isl3 -r 2>&1 | nodebug > $w.txt
  diff -u $TESTDIR/regress/gold/vlog_2state_isl3.txt $w.txt
done
