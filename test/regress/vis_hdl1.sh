set -xe

# A UVM-style register backdoor by a path built at run time (vis_hdl1.sv),
# which the access plan cannot see: with the default --access=auto a flop
# that only logic reads, which svsim then holds without a kernel signal, is
# read and deposited with its true value, as with every signal visible; a
# net that no logic reads gives an error and ok=0, never a stale value

unset NVC_ACCESS NVC_SV_ENGINE NVC_RTL_ISLANDS

out() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^SVSIM' || true
}

nvc --work=woff -a $TESTDIR/regress/vis_hdl1.sv -e --rtl-islands=off \
    vis_hdl1 -r 2>&1 | out > off.txt
grep -q '^deposit r: ok=1 value=40 q=41' off.txt
grep -q '^read r\[6:4\]: ok=1 value=100' off.txt
grep -q '^read unused: ok=1' off.txt

for e in islands fast; do
  nvc --work=w$e -a $TESTDIR/regress/vis_hdl1.sv
  nvc --work=w$e -e --sv-engine=$e vis_hdl1
  nvc --work=w$e -r vis_hdl1 2>&1 | out > $e.txt
  nvc --work=w$e -r --access=full vis_hdl1 2>&1 | out > $e.full.txt
  diff -u off.txt $e.full.txt
done

diff -u off.txt islands.txt

# The SV engine leaves out the unread net: the flop reads the same
grep -E '^(read|deposit|clocked) r' off.txt > off.r.txt
grep -E '^(read|deposit|clocked) r' fast.txt > fast.r.txt
diff -u off.r.txt fast.r.txt
grep -q '^read unused: ok=0' fast.txt
grep -q 'signal vis_hdl1.u.unused is not visible; rerun with --access=r:vis_hdl1.u.\*' fast.txt
