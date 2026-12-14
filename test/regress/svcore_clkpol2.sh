set -xe

# Time-zero edges of derived clocks resolved to their source clock:
# the values equal --rtl-islands=off, with two-state clocks as well

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    -e '^SVCORE' -e '^  ' || true
}

nvc --work=woff -a $TESTDIR/regress/svcore_clkpol2.sv \
    -e --rtl-islands=off svcore_clkpol2 -r 2>&1 | nodebug > off.txt
NVC_SV_CORE_DUMP=1 NVC_SV_CORE_STATS=1 nvc --work=wc \
    -a $TESTDIR/regress/svcore_clkpol2.sv \
    -e --sv-engine=core svcore_clkpol2 -r > c.raw 2>&1
nodebug < c.raw > c.txt

test $(wc -l < off.txt) -eq 9
diff -u off.txt c.txt

grep -q "^SVCORE: 1 regions" c.raw
