set -xe

# --2state: the kernel alone, the RTL islands and the SV engine give the
# same values for nets and continuous assignments (vlog_2state_all1.sv)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_2STATE NVC_2STATE_TIME0

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
     -e '^SVSIM' || true
}

for m in islands all; do
  for e in "isl:--sv-engine=islands" "sv:--sv-engine=fast" \
           "kern:--rtl-islands=off"; do
    w=${e%%:*}$m
    nvc --work=w$w -a $TESTDIR/regress/vlog_2state_all1.sv \
        -e ${e#*:} --2state=$m vlog_2state_all1 -r 2>&1 | nodebug > $w.txt
    sed -n "s/^$m: //p" $TESTDIR/regress/gold/vlog_2state_all1.txt \
      | diff -u - $w.txt
  done
done
