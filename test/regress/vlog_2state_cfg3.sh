set -xe

# --2state=islands when an instance clause binds an instance in a generate
# block, with elaboration and run in one command or separately: processes
# feeding the instances in generate blocks are two-state in every engine,
# as without the configuration (vlog_2state_cfg3.sv)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_2STATE NVC_2STATE_TIME0

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
     -e '^SVSIM' || true
}

for e in "isl:--sv-engine=islands" "sv:--sv-engine=fast" \
         "auto:--sv-engine=auto" "kern:--rtl-islands=off"; do
  w=${e%%:*}
  nvc --work=w$w -a $TESTDIR/regress/vlog_2state_cfg3.sv
  for top in v2c3_ref v2c3_cfg; do
    nvc --work=w$w -e ${e#*:} --2state $top -r 2>&1 | nodebug > $w-$top.txt
    diff -u $TESTDIR/regress/gold/vlog_2state_cfg3.txt $w-$top.txt
  done
  nvc --work=w$w -e ${e#*:} --2state v2c3_cfg
  nvc --work=w$w -r v2c3_cfg 2>&1 | nodebug > $w-sep.txt
  diff -u $TESTDIR/regress/gold/vlog_2state_cfg3.txt $w-sep.txt
done
