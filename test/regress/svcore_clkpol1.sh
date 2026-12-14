set -xe

# Clock polarity selects and inverters of cell models are seen through: the
# cells are in the clock domains of clk; the values equal --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    -e '^SVCORE' -e '^  ' || true
}

nvc --work=woff -a $TESTDIR/regress/svcore_clkpol1.v \
    -e --rtl-islands=off svcore_clkpol1 -r 2>&1 | nodebug > off.txt
NVC_SV_CORE_DUMP=1 NVC_SV_CORE_STATS=1 nvc --work=wc \
    -a $TESTDIR/regress/svcore_clkpol1.v \
    -e --sv-engine=core svcore_clkpol1 -r > c.raw 2>&1
nodebug < c.raw > c.txt

test $(wc -l < off.txt) -eq 40
diff -u off.txt c.txt

# posedge and negedge of clk, each with the time-zero rule of its derived
# clock, and the unconnected clock pins
grep -q "^SVCORE: 1 regions" c.raw
grep -q "clk_dom=5 " c.raw
