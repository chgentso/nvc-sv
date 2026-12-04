set -xe

# --2state=islands: processes whose outputs feed a child instance are
# two-state in every engine (vlog_2state_isl10.sv); vlog_2state_isl11
# elaborates and runs separately

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_2STATE NVC_2STATE_TIME0

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
     -e '^SVSIM' || true
}

for e in "isl:--sv-engine=islands" "sv:--sv-engine=fast" \
         "auto:--sv-engine=auto" "kern:--rtl-islands=off"; do
  w=${e%%:*}
  nvc --work=w$w -a $TESTDIR/regress/vlog_2state_isl10.sv \
      -e ${e#*:} --2state vlog_2state_isl10 -r 2>&1 | nodebug > $w.txt
  diff -u $TESTDIR/regress/gold/vlog_2state_isl10.txt $w.txt
done
