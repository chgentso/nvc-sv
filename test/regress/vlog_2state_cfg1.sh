set -xe

# --2state=islands in a design elaborated through a configuration, with
# elaboration and run in one command or separately: processes feeding a
# child instance are two-state in every engine (vlog_2state_cfg1.sv)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_2STATE NVC_2STATE_TIME0

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
     -e '^SVSIM' || true
}

for e in "isl:--sv-engine=islands" "sv:--sv-engine=fast" \
         "auto:--sv-engine=auto" "kern:--rtl-islands=off"; do
  w=${e%%:*}
  nvc --work=w$w -a $TESTDIR/regress/vlog_2state_cfg1.sv \
      -e ${e#*:} --2state v2c1_cfg -r 2>&1 | nodebug > $w.txt
  diff -u $TESTDIR/regress/gold/vlog_2state_cfg1.txt $w.txt
  nvc --work=w$w -e ${e#*:} --2state v2c1_cfg
  nvc --work=w$w -r v2c1_cfg 2>&1 | nodebug > $w-sep.txt
  diff -u $TESTDIR/regress/gold/vlog_2state_cfg1.txt $w-sep.txt
done
