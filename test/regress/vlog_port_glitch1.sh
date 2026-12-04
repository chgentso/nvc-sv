set -xe

# A glitch of a variable wakes an always @* in the same module with
# every SV engine; across a port both outcomes are legal (see the .sv).

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_ARM

nvc --work=w0 -a $TESTDIR/regress/vlog_port_glitch1.sv \
    -e --rtl-islands=off vlog_port_glitch1 -r > off.txt 2>&1
nvc --work=w1 -a $TESTDIR/regress/vlog_port_glitch1.sv \
    -e --sv-engine=islands vlog_port_glitch1 -r > isl.txt 2>&1
NVC_SVSIM_STATS=1 nvc --work=w2 -a $TESTDIR/regress/vlog_port_glitch1.sv \
    -e --sv-engine=fast vlog_port_glitch1 -r > fast.txt 2>&1
nvc --work=w3 -a $TESTDIR/regress/vlog_port_glitch1.sv \
    -e vlog_port_glitch1 -r > auto.txt 2>&1

grep -q 'o1=0000 o2=0000' off.txt
grep -q 'PORT_GLITCH_SAME#0 svsim (' fast.txt
for f in off isl fast auto; do
  grep -q '^PASSED' $f.txt
done
