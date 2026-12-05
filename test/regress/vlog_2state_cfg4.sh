set -xe

# --2state=islands when instance clauses bind the instances of one list,
# also one in a generate block, to different modules, with elaboration and
# run in one command or separately: processes feeding the instances are
# two-state in every engine, as without the configuration
# (vlog_2state_cfg4.sv)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_2STATE NVC_2STATE_TIME0

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
     -e '^SVSIM' || true
}

for e in "isl:--sv-engine=islands" "sv:--sv-engine=fast" \
         "auto:--sv-engine=auto" "kern:--rtl-islands=off"; do
  w=${e%%:*}
  nvc --work=w$w -a $TESTDIR/regress/vlog_2state_cfg4.sv
  for top in v2c4_ref v2c4_cfg; do
    nvc --work=w$w -e ${e#*:} --2state $top -r 2>&1 | nodebug > $w-$top.txt
    diff -u $TESTDIR/regress/gold/vlog_2state_cfg4.txt $w-$top.txt
  done
  nvc --work=w$w -e ${e#*:} --2state v2c4_cfg
  nvc --work=w$w -r v2c4_cfg 2>&1 | nodebug > $w-sep.txt
  diff -u $TESTDIR/regress/gold/vlog_2state_cfg4.txt $w-sep.txt
done
