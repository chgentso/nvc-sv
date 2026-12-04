set -xe

# A select of a concatenation in every engine, four-state and with
# --2state=all (vlog_2state_concsel1.sv)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_2STATE NVC_2STATE_TIME0

for m in off all; do
  for e in "isl:--sv-engine=islands" "sv:--sv-engine=fast" \
           "auto:--sv-engine=auto" "kern:--rtl-islands=off"; do
    w=${e%%:*}$m
    nvc --work=w$w -a $TESTDIR/regress/vlog_2state_concsel1.sv \
        -e ${e#*:} --2state=$m vlog_2state_concsel1 -r 2>&1 \
      | grep -E 'PASSED|FAILED' > $w.txt
    echo PASSED | diff -u - $w.txt
  done
done
