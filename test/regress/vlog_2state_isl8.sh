set -xe

# --2state=islands: a variable several flip-flops write starts at 0 in every
# engine (vlog_2state_isl8.sv)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
     -e '^SVSIM' || true
}

for m in islands; do
  for e in "isl:--sv-engine=islands" "sv:--sv-engine=fast" \
           "kern:--rtl-islands=off"; do
    w=${e%%:*}$m
    nvc --work=w$w -a $TESTDIR/regress/vlog_2state_isl8.sv \
        -e ${e#*:} --2state=$m vlog_2state_isl8 -r 2>&1 | nodebug > $w.txt
    diff -u $TESTDIR/regress/gold/vlog_2state_isl8.txt $w.txt
  done
done
