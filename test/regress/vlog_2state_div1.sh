set -xe

# Two-state division and modulus by zero and zero to a negative power
# (vlog_2state_div1.sv): with --2state=all the result is 0 whatever the
# width in the kernel, the RTL islands and svsim.  Values wider than 64
# bits used to take the value plane of the four-state result (all ones)
# in compiled code.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
     -e '^SVSIM' || true
}

for e in "off:--rtl-islands=off" "isl:" "sv:--sv-engine=fast"; do
  w=${e%%:*}
  nvc --work=w$w -a $TESTDIR/regress/vlog_2state_div1.sv \
      -e ${e#*:} --2state=all vlog_2state_div1 -r 2>&1 | nodebug > $w.txt
  diff -u $TESTDIR/regress/gold/vlog_2state_div1.txt $w.txt
done

# Four-state: x
nvc --work=w4 -a $TESTDIR/regress/vlog_2state_div1.sv -e vlog_2state_div1 \
    -r 2>&1 | grep -q '^q=x* r=x* q8=xx r8=xx sq=x* sr=x* e8=xx e=x*$'
