set -xe

# NVC_SVSIM_EXCLUDE keeps the module bodies it names in islands under
# --sv-engine=fast; the results do not change

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nodelta() {
  sed -e 's/^\(\*\* [A-Za-z]*: [0-9a-z]*\)+[0-9]*:/\1:/'
}

NVC_SVSIM_EXCLUDE='nothing*,*.uniq1_dut#*' NVC_SVSIM_STATS=1 \
  nvc --work=wx -a $TESTDIR/regress/svsim_uniq1.sv \
    -e --sv-engine=fast svsim_uniq1 -r 2>&1 | nodebug > x.raw

grep -q '^SVSIM: WX.UNIQ1_DUT#0 islands (excluded)' x.raw
grep -v '^SVSIM' x.raw > x.txt
(nodelta < $TESTDIR/regress/gold/svsim_uniq1.txt | LC_ALL=C sort) > ps1.tmp || true
(nodelta < x.txt | LC_ALL=C sort) > ps2.tmp || true
diff -u ps1.tmp \
     ps2.tmp
