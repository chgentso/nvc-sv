set -xe

# Intermediate values of a division by zero
# (vlog_2state_div2.sv): with --2state=all the quotient is 0 and its
# complement all ones in the kernel, the RTL islands and svsim; four-state: x

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
     -e '^SVSIM' || true
}

for e in "off:--rtl-islands=off" "isl:" "sv:--sv-engine=fast"; do
  w=${e%%:*}
  nvc --work=w$w -a $TESTDIR/regress/vlog_2state_div2.sv \
      -e ${e#*:} --2state=all vlog_2state_div2 -r 2>&1 | nodebug > $w.txt
  diff -u $TESTDIR/regress/gold/vlog_2state_div2.txt $w.txt
done

# Four-state: x
nvc --work=w4 -a $TESTDIR/regress/vlog_2state_div2.sv -e vlog_2state_div2 \
    -r 2>&1 | grep -q '^q=xx r=xx e=xx kq=xx kr=xx ke=xx$'
