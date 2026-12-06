set -xe

# Delay-free non-blocking assignments inside combinational always blocks
# are absorbed into svsim with exact Active-vs-NBA semantics.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_comb_nba1.sv \
    -e --rtl-islands=off svsim_comb_nba1 -r 2>&1 | nodebug > off.txt
nvc --work=wdef -a $TESTDIR/regress/svsim_comb_nba1.sv \
    -e svsim_comb_nba1 -r 2>&1 | nodebug > def.txt
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_comb_nba1.sv \
    -e --sv-engine=fast svsim_comb_nba1 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
diff -u off.txt def.txt
diff -u off.txt f.txt

# comb_nba_dut absorbs all comb-NBA blocks, FF, and assigns with 0 ejected
grep -q "^SVSIM-DESC: WF\.COMB_NBA_DUT#0 .*comb=4 ff=1 " f.raw
! grep -q "^SVSIM-DESC: WF\.COMB_NBA_DUT#0 .*ejected:" f.raw
