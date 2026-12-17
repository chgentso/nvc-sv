set -xe

# A carry chain written as vectors is a combinational cycle between whole
# nets but not between bits: svsim runs it with --sv-engine=fast and the
# values equal those of --rtl-islands=off.  A loop between bits stays in
# the kernel

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_carry1.v \
    -e --rtl-islands=off svsim_carry1 -r 2>&1 | nodebug > off.txt
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_carry1.v \
    -e --sv-engine=fast svsim_carry1 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
(nodebug < $TESTDIR/regress/gold/svsim_carry1.txt) > ps1.tmp || true
diff -u ps1.tmp off.txt
diff -u off.txt f.txt

grep -q "^SVSIM: WF.T_CARRY4#0 svsim (4 cones)" f.raw
grep -q "^SVSIM: WF.T_LOOP#0 islands (comb cycle)" f.raw
