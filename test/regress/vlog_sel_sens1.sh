set -xe

# The index of a select in front of another select or a member (a[p][3:0],
# s[p].m) is read by a continuous assignment: the RTL kernel did not wake
# the assignment when only p changed.  The same output with the RTL
# islands off, the default engines and the core engine.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_ACCESS

out() { grep -v -e '^\*\* ' -e '^   Initial procedure' || true; }

nvc --work=k -a $TESTDIR/regress/vlog_sel_sens1.sv -e --rtl-islands=off \
    vlog_sel_sens1 -r 2>&1 | out > k.txt
diff -u $TESTDIR/regress/gold/vlog_sel_sens1.txt k.txt

nvc --work=d -a $TESTDIR/regress/vlog_sel_sens1.sv -e vlog_sel_sens1 \
    -r 2>&1 | out > d.txt
diff -u $TESTDIR/regress/gold/vlog_sel_sens1.txt d.txt

NVC_SV_ENGINE=core nvc --work=c -a $TESTDIR/regress/vlog_sel_sens1.sv \
    -e vlog_sel_sens1 -r 2>&1 | out > c.txt
diff -u $TESTDIR/regress/gold/vlog_sel_sens1.txt c.txt
