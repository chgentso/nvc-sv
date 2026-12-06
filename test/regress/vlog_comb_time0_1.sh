set -xe

# An always_comb procedure runs after all the others have started at time
# zero (IEEE 1800-2017 9.2.2.2): the reference kernel, the RTL islands and
# the SV engine see its first writes as events

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

src=$TESTDIR/regress/vlog_comb_time0_1.sv
gold=$TESTDIR/regress/gold/vlog_comb_time0_1.txt

nvc --work=woff -a $src -e --rtl-islands=off vlog_comb_time0_1 -r 2>&1 \
    | nodebug > off.txt
nvc --work=wi -a $src -e vlog_comb_time0_1 -r 2>&1 | nodebug > isl.txt
nvc --work=wf -a $src -e --sv-engine=fast vlog_comb_time0_1 -r 2>&1 \
    | nodebug > fast.txt

diff -u $gold off.txt
diff -u $gold isl.txt
diff -u $gold fast.txt
