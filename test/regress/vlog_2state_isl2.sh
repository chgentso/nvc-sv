set -xe

# --2state=islands: a continuous assignment the RTL islands leave to the
# kernel is two-state as in the SV engine (vlog_2state_isl2.sv)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
     -e '^SVSIM' || true
}

# The order of the processes woken at time zero is not defined
t0sort() { { grep ' t=0$' $1 | sort; grep -v ' t=0$' $1; } || true; }

for e in "isl:--sv-engine=islands" "sv:--sv-engine=fast" \
         "kern:--rtl-islands=off"; do
  w=${e%%:*}
  nvc --work=w$w -a $TESTDIR/regress/vlog_2state_isl2.sv \
      -e ${e#*:} --2state vlog_2state_isl2 -r 2>&1 | nodebug > $w.txt
  (t0sort $w.txt) > ps1.tmp || true
  diff -u $TESTDIR/regress/gold/vlog_2state_isl2.txt ps1.tmp
done
