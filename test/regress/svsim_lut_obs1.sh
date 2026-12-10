set -xe

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_ACCESS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
     -e '^SVSIM' -e 'Note: ' || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_lut_obs1.sv \
    -e --rtl-islands=off svsim_lut_obs1
nvc --work=woff -r svsim_lut_obs1 2>&1 | nodebug > off.txt
nvc --work=woff -r --format=vcd --wave=off.vcd svsim_lut_obs1 2>&1 | nodebug > off_w.txt

nvc --work=wf -a $TESTDIR/regress/svsim_lut_obs1.sv \
    -e --sv-engine=fast svsim_lut_obs1
nvc --work=wf -r svsim_lut_obs1 2>&1 | nodebug > fast.txt
nvc --work=wf -r --format=vcd --wave=fast.vcd svsim_lut_obs1 2>&1 | nodebug > fast_w.txt
nvc --work=wf -r --format=fst --wave=fast.fst svsim_lut_obs1 2>&1 | nodebug > fast_fst.txt

diff -u off.txt fast.txt
diff -u off_w.txt fast_w.txt
diff -u off_w.txt fast_fst.txt
test -s fast.fst
test -s fast.vcd
grep -q 'obs n7=' fast.txt
