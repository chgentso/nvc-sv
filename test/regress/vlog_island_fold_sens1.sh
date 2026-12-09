set -xe

# Constant if/case folding inside always_comb must rebuild its implicit
# sensitivity list so dead-branch signals do not remain in comb_ctrl and
# eject reporting always_comb blocks from RTL islands.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_ISLAND_STATS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/vlog_island_fold_sens1.sv \
    -e --rtl-islands=off vlog_island_fold_sens1 -r 2>&1 | nodebug > off.txt

NVC_ISLAND_STATS=1 nvc --work=wisl -a $TESTDIR/regress/vlog_island_fold_sens1.sv \
    -e --sv-engine=islands vlog_island_fold_sens1 -r 2>&1 | nodebug > isl.raw

nvc --work=wfast -a $TESTDIR/regress/vlog_island_fold_sens1.sv \
    -e --sv-engine=fast vlog_island_fold_sens1 -r 2>&1 | nodebug > fast.txt

grep -v '^ISLAND_STATS:' isl.raw > isl.txt

diff -u off.txt isl.txt
sed 's/ns+[0-9]*:/ns:/g' off.txt > off.nodelta
sed 's/ns+[0-9]*:/ns:/g' fast.txt > fast.nodelta
diff -u off.nodelta fast.nodelta

# The reporting always_comb block inside the generate block must remain fused
# in comb_fold_dut's RTL island rather than being ejected via no_fuse.
grep -q 'ISLAND_STATS: .*WISL\.COMB_FOLD_DUT\.\$island_shared_comb' isl.raw
