set -xe

# Chunk functions of --sv-engine=fast (svsim_chunk1.sv): seven cones with
# 2-state variants (NVC_SVSIM_2S=1) need two chunk functions, one without
# the variants; the output equals that of --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_chunk1.sv \
    -e --rtl-islands=off svsim_chunk1 -r 2>&1 | nodebug > off.txt
NVC_SVSIM_2S=1 NVC_SVSIM_STATS=1 nvc --work=wf \
    -a $TESTDIR/regress/svsim_chunk1.sv -e --sv-engine=fast svsim_chunk1 \
    -r 2>&1 | nodebug > f.raw
NVC_SVSIM_STATS=1 nvc --work=wx \
    -a $TESTDIR/regress/svsim_chunk1.sv -e --sv-engine=fast svsim_chunk1 \
    -r 2>&1 | nodebug > x.raw

grep -v '^SVSIM' f.raw > f.txt
grep -v '^SVSIM' x.raw > x.txt
diff -u $TESTDIR/regress/gold/svsim_chunk1.txt off.txt
diff -u off.txt f.txt
diff -u off.txt x.txt

grep -q '^SVSIM-DESC: WF.SC_DUT#0 procs=7/7 cones=7 .* chunks=2 ' f.raw
grep -q '^SVSIM-DESC: WX.SC_DUT#0 procs=7/7 cones=7 .* chunks=1 ' x.raw
