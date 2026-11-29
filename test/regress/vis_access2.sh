set -xe

# A bound checker makes the nets of its port connections visible, and a
# scoped $dumpvars only its scopes (vis_access2.sv); the output does not
# change with --access=auto, with either engine

unset NVC_ACCESS NVC_SV_ENGINE

out() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
     -e 'Warning' -e '^ *[|>=]' -e '^ *[0-9]* |' -e '^$' || true
}

body() {
  grep -v '^#' $1 | sed 's| (/[^ ]*/| (|'
}

nvc -a $TESTDIR/regress/vis_access2.sv -e vis_access2 -r 2>&1 | out > plain.txt
nvc -r --access=auto --access-report=auto.txt vis_access2 2>&1 | out > run1.txt
diff -u plain.txt run1.txt
body auto.txt > auto.body
diff -u $TESTDIR/regress/gold/vis_access2.txt auto.body

nvc --work=wf -a $TESTDIR/regress/vis_access2.sv -e --sv-engine=fast \
    vis_access2
nvc --work=wf -r --access=auto --access-report=f.txt vis_access2 2>&1 \
    | out > run2.txt
diff -u plain.txt run2.txt
grep -q '^r  vis_access2.dut.u  connected to a visible port' f.txt
grep -q '^r  vis_access2.dut.c0.v ' f.txt
grep -q '^-  vis_access2.dut.u1.t ' f.txt
