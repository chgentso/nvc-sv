set -xe

# always_comb blocks with unique or priority checks under --sv-engine=fast
# report exactly as with --rtl-islands=off (the order of the reports of one
# time step is free)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_guard1.sv \
    -e --rtl-islands=off svsim_guard1 -r 2>&1 \
  | sed -e 's/\(ns\|ms\)+[0-9]*:/\1:/' | nodebug | sort > off.txt
NVC_SVSIM_STATS=1 NVC_SVSIM_STRICT=1 nvc --work=wf \
    -a $TESTDIR/regress/svsim_guard1.sv \
    -e --sv-engine=fast svsim_guard1 -r 2>&1 \
  | sed -e 's/\(ns\|ms\)+[0-9]*:/\1:/' | nodebug > f.raw

grep -v '^SVSIM' f.raw | sort > f.txt
cat off.txt
test $(grep -c 'priority case violation' off.txt) = 10
test $(grep -c 'unique case violation' off.txt) = 2
diff -u off.txt f.txt
# The block with a variable memory index stays in the kernel
grep -q "^SVSIM-DESC: WF.SVSIM_GUARD1_DUT#0 procs=6/7 .* ejected:non_rtl_sensitivity=1" f.raw
