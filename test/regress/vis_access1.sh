set -xe

# Signal visibility plan (vis_access1.sv): --access-report with the default
# (auto), --access=full, access globs and files, NVC_ACCESS,
# and the run options which imply visibility; the simulation output does
# not change with any of them

unset NVC_ACCESS NVC_SV_ENGINE

out() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
     -e 'Warning' -e '^ *[|>=]' -e '^ *[0-9]* |' -e '^$' || true
}

body() {
  grep -v '^#' $1 | sed 's| (/[^ ]*/| (|'
}

echo 00 > vis_access1.hex

nvc -a $TESTDIR/regress/vis_access1.sv -e vis_access1 -r 2>&1 | out > plain.txt
nvc -a $TESTDIR/regress/vis_access1.sv -e vis_access1_dv
nvc --work=wdbg -a $TESTDIR/regress/vis_access1.sv -e --debug-stmts vis_access1

# --access=full: every signal visible, the report gives the levels of auto
nvc -r --access=full --access-report=full.txt vis_access1 2>&1 | out > run1.txt
diff -u plain.txt run1.txt
grep -q '^# In effect: every signal can be read and written (--access=full)' \
     full.txt
body full.txt > full.body
diff -u $TESTDIR/regress/gold/vis_access1.txt full.body

# Default and --access=auto give the same levels
nvc -r --access-report=def.txt vis_access1 2>&1 | out > run0.txt
diff -u plain.txt run0.txt
grep -q '^# In effect: the levels below' def.txt
nvc -r --access=auto --access-report=auto.txt vis_access1 2>&1 | out > run2.txt
diff -u plain.txt run2.txt
grep -q '^# In effect: the levels below' auto.txt
body auto.txt > auto.body
diff -u full.body auto.body
body def.txt > def.body
diff -u full.body def.body

# Report to standard output
nvc -r --access=auto --access-report vis_access1 > stdout.txt 2>&1
grep -q '^rw vis_access1.forced  force or procedural assign' stdout.txt

# Globs: one level with *, any depth with **, r: and rw:, removal
nvc -r --access='r:VIS_ACCESS1.dut.u0.*' --access-report=g1.txt vis_access1
grep -q '^r  vis_access1.dut.u0.t2  --access=r:VIS_ACCESS1.dut.u0.\*' g1.txt
grep -q '^-  vis_access1.dut.u1.t2' g1.txt
grep -q '^-  vis_access1.dut.g\[0\].gw' g1.txt
nvc -r --access=vis_access1:dut:**,-vis_access1.dut.u1.* --access-report=g2.txt \
    vis_access1
grep -q '^rw vis_access1.dut.g\[1\].gw  --access=vis_access1:dut:\*\*' g2.txt
grep -q '^rw vis_access1.dut.u0.t2' g2.txt
grep -q '^-  vis_access1.dut.u1.t2' g2.txt
grep -q '^r  vis_access1.dut.u1.t1  hierarchical reference' g2.txt

# Access file: the format of a waveform include file
cat > acc.txt <<EOT
# comment
r:vis_access1.dut.g[*].*   # generate scopes
vis_access1.dut.u1.t2
-vis_access1.dut.g[1].gw
EOT
nvc -r --access-file=acc.txt --access-report=f.txt vis_access1
grep -q '^r  vis_access1.dut.g\[0\].gw  acc.txt:2=r:vis_access1.dut.g\[\*\].\*' f.txt
grep -q '^-  vis_access1.dut.g\[1\].gw' f.txt
grep -q '^rw vis_access1.dut.u1.t2  acc.txt:3' f.txt

# NVC_ACCESS, the command line wins
NVC_ACCESS=full nvc -r --access-report=e1.txt vis_access1
grep -q '(NVC_ACCESS=full)' e1.txt
NVC_ACCESS=full nvc -r --access=auto --access-report=e2.txt vis_access1
grep -q '^# In effect: the levels below' e2.txt
NVC_ACCESS=vis_access1.dut.u0.t1 nvc -r --access-report=e3.txt vis_access1
grep -q '^rw vis_access1.dut.u0.t1  NVC_ACCESS=vis_access1.dut.u0.t1' e3.txt

# --wave reads everything it dumps
nvc -r --access=auto --wave --access-report=w1.txt vis_access1 > w1.out 2>&1
grep -q 'signals written to the waveform dump are visible' w1.out
grep -q '^r  vis_access1.dut.u0.t1  --wave$' w1.txt
if grep -q '^- ' w1.txt; then exit 1; fi
nvc -r --access=auto --wave --include='*u0*' --exclude='*u0*t2' \
    --access-report=w2.txt vis_access1
grep -q '^r  vis_access1.dut.u0.t1  --wave (include \*\*u0\*\*)' w2.txt
grep -q '^-  vis_access1.dut.u0.t2' w2.txt
grep -q '^-  vis_access1.dut.u1.t2' w2.txt

# Run options which imply full visibility unless --access is given
TEST_NAME=none nvc -r --load=$NVC_PLUGIN_PATH/vpi_test.so \
    --access-report=l1.txt vis_access1 > l1.out 2>&1
grep -q '(--load)' l1.txt
TEST_NAME=none nvc -r --load=$NVC_PLUGIN_PATH/vpi_test.so --access=auto \
    --access-report=l2.txt vis_access1 > l2.out 2>&1
grep -q '^# In effect: the levels below' l2.txt
grep -q -- '--load does not make every signal visible' l2.out
nvc --work=wdbg -r --access-report=d1.txt vis_access1
grep -q '(--debug-stmts)' d1.txt

# $dumpvars reads every signal
nvc -r --access=auto --access-report=dv.txt vis_access1_dv
grep -q '^r  vis_access1_dv.b  \$dumpvars' dv.txt

# Errors
if nvc -r --access=r: vis_access1 2> err1.txt; then exit 1; fi
grep -q "invalid access specification 'r:' in --access" err1.txt
if nvc -r --access-file=missing.txt vis_access1 2> err2.txt; then exit 1; fi
grep -q 'cannot open missing.txt' err2.txt
