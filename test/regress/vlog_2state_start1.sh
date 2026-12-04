set -xe

# A variable has no event when the simulation starts, whatever its initial
# value, in every engine (vlog_2state_start1.sv)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_2STATE NVC_2STATE_TIME0

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
     -e '^SVSIM' || true
}

for m in off islands all; do
  for e in "isl:--sv-engine=islands" "sv:--sv-engine=fast" \
           "kern:--rtl-islands=off"; do
    w=${e%%:*}$m
    nvc --work=w$w -a $TESTDIR/regress/vlog_2state_start1.sv \
        -e ${e#*:} --2state=$m vlog_2state_start1 -r 2>&1 | nodebug > $w.txt
    sed -n "s/^$m: //p" $TESTDIR/regress/gold/vlog_2state_start1.txt \
      | diff -u - $w.txt
  done
done
