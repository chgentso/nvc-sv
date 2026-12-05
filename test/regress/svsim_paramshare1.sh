set -xe

# Instances that differ only in packed data parameters share one compiled body
# while preserving exact per-instance values across svsim, islands, and kernel.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_NO_PARAM_SHARE

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_paramshare1.v \
    -e --rtl-islands=off svsim_paramshare1 -r 2>&1 | nodebug > off.txt
nvc --work=wisl -a $TESTDIR/regress/svsim_paramshare1.v \
    -e --sv-engine=islands svsim_paramshare1 -r 2>&1 | nodebug > isl.txt
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_paramshare1.v \
    -e --sv-engine=fast svsim_paramshare1 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
diff -u $TESTDIR/regress/gold/svsim_paramshare1.txt off.txt
diff -u off.txt isl.txt
diff -u off.txt f.txt

# All four LUT instances share a single body (#0 only, no #1)
grep -q "^SVSIM-DESC: WF.SVSIM_PS_LUT4#0 " f.raw
! grep -q "^SVSIM-DESC: WF.SVSIM_PS_LUT4#1 " f.raw

# Four FF instances share two bodies by structural NEG_CLK (#0 and #1, no #2)
grep -q "^SVSIM-DESC: WF.SVSIM_PS_FF#0 " f.raw
grep -q "^SVSIM-DESC: WF.SVSIM_PS_FF#1 " f.raw
! grep -q "^SVSIM-DESC: WF.SVSIM_PS_FF#2 " f.raw
