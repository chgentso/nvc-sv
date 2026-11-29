set -xe

# Whole and part updates of a 600-bit vector in
# the island engine (vlog_island_wide2.sv): the output equals that of
# --rtl-islands=off

unset NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/vlog_island_wide2.sv \
    -e --rtl-islands=off vlog_island_wide2 -r 2>&1 | nodebug > off.txt
nvc --work=wd -a $TESTDIR/regress/vlog_island_wide2.sv \
    -e vlog_island_wide2 -r 2>&1 | nodebug > d.txt

diff -u $TESTDIR/regress/gold/vlog_island_wide2.txt off.txt
diff -u off.txt d.txt
