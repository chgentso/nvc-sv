set -xe

# Data-driven leaf-cell instance descriptors (svsim_leafdesc1.sv):
# verifies exact output parity across --rtl-islands=off, default, --sv-engine=fast,
# --access=full, separate -e/-r, chained -e -r, and NVC_ELAB_MIR=0, plus
# byte-identical FST dump between NVC_LEAF_DESC=1 and NVC_LEAF_DESC=0.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_ACCESS NVC_LEAF_DESC NVC_LEAF_DESC_STATS NVC_ELAB_MIR

nodebug() {
  grep -v -e '^\*\* Debug:' -e '^\*\* Note: leaf_desc:' -e '\$finish called' \
       -e '^   Initial procedure' -e '^SVSIM' -e 'writing .* waveform' || true
}

# Reference: --rtl-islands=off with leaf descriptors disabled
NVC_LEAF_DESC=0 nvc --work=wref -a $TESTDIR/regress/svsim_leafdesc1.sv \
    -e --rtl-islands=off svsim_leafdesc1 -r 2>&1 | nodebug > ref.txt
grep -q 'SCOPE=svsim_leafdesc1.dut.u_probe' ref.txt
grep -q 'T=14 resp=1110 zspec=0' ref.txt
grep -q 'T=26 forced resp=1110 zspec=0' ref.txt
grep -q 'T=38 released resp=1000 zspec=0' ref.txt

# Default engine (separate -e and -r, leaf descriptors persisted in .elab.mir)
nvc --work=wdef -a $TESTDIR/regress/svsim_leafdesc1.sv -e svsim_leafdesc1
NVC_LEAF_DESC_STATS=1 nvc --work=wdef -r --stats svsim_leafdesc1 > def.raw 2>&1
grep -q 'leaf_desc: descs=[1-9][0-9]* ports=[1-9][0-9]* links=[0-9]* .* hits=[1-9][0-9]*' def.raw
grep -q 'elab_mir:yes recovered:0' def.raw
nodebug < def.raw | grep -v -e '^\*\* Note: setup:' -e 'elab_mir:' > def.txt
diff -u ref.txt def.txt

# --sv-engine=fast (separate -e and -r): all 12 leaf scopes including 3 port links persisted
NVC_SV_ENGINE=fast nvc --work=wfasts -a $TESTDIR/regress/svsim_leafdesc1.sv -e svsim_leafdesc1
NVC_SV_ENGINE=fast NVC_LEAF_DESC_STATS=1 nvc --work=wfasts -r --stats svsim_leafdesc1 > fasts.raw 2>&1
grep -q 'leaf_desc: descs=12 ports=25 links=3 parts=4 res=1 hits=12' fasts.raw
grep -q 'elab_mir:yes recovered:0' fasts.raw
nodebug < fasts.raw | grep -v -e '^\*\* Note: setup:' -e 'elab_mir:' > fasts.txt
diff -u ref.txt fasts.txt

# --sv-engine=fast (chained -e -r): all 12 leaf scopes including u_zspec and 3 port links
NVC_LEAF_DESC_STATS=1 nvc --work=wfast -a $TESTDIR/regress/svsim_leafdesc1.sv \
    -e --sv-engine=fast svsim_leafdesc1 -r > fast.raw 2>&1
grep -q 'leaf_desc: descs=12 ports=25 links=3 parts=4 res=1 hits=12' fast.raw
nodebug < fast.raw > fast.txt
diff -u ref.txt fast.txt

# --access=full with NVC_ELAB_MIR=0
NVC_ELAB_MIR=0 nvc --work=wfull -a $TESTDIR/regress/svsim_leafdesc1.sv \
    -e --sv-engine=fast svsim_leafdesc1 -r --access=full 2>&1 | nodebug > full.txt
diff -u ref.txt full.txt

# Identical FST dump (via fstdump, avoiding 1s FST header timestamp races):
# NVC_LEAF_DESC=1 vs NVC_LEAF_DESC=0
NVC_LEAF_DESC=1 nvc --work=wfon -a $TESTDIR/regress/svsim_leafdesc1.sv \
    -e --sv-engine=fast svsim_leafdesc1 -r --wave=on.fst > /dev/null 2>&1
NVC_LEAF_DESC=0 nvc --work=wfoff -a $TESTDIR/regress/svsim_leafdesc1.sv \
    -e --sv-engine=fast svsim_leafdesc1 -r --wave=off.fst > /dev/null 2>&1
fstdump on.fst > on.dump
fstdump off.fst > off.dump
diff -u on.dump off.dump
