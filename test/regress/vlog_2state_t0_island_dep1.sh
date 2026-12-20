set -xe

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_2STATE NVC_2STATE_TIME0

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
     -e '^SVSIM' || true
}

nvc --work=w_ref -a $TESTDIR/regress/vlog_2state_t0_island_dep1.sv \
    -e --rtl-islands=off --2state=all vlog_2state_t0_island_dep1 -r 2>&1 \
    | nodebug | sort > ref.txt

nvc --work=w_isl -a $TESTDIR/regress/vlog_2state_t0_island_dep1.sv \
    -e --2state=all vlog_2state_t0_island_dep1 -r 2>&1 \
    | nodebug | sort > isl.txt

diff -u ref.txt isl.txt
grep -q "Q direct=101101 comb=011010 comb_s=011010 wire_s=100101" isl.txt
