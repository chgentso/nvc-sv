set -xe

# --2state: a flip-flop whose asynchronous reset is active from time zero is
# reset at time zero in every engine (vlog_2state_isl7.sv)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
     -e '^SVSIM' || true
}

for m in islands all; do
  for e in "isl:--sv-engine=islands" "sv:--sv-engine=fast" \
           "kern:--rtl-islands=off"; do
    w=${e%%:*}$m
    nvc --work=w$w -a $TESTDIR/regress/vlog_2state_isl7.sv \
        -e ${e#*:} --2state=$m vlog_2state_isl7 -r 2>&1 | nodebug > $w.txt
    diff -u $TESTDIR/regress/gold/vlog_2state_isl7.txt $w.txt
  done
done
