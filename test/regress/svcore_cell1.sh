set -xe

# Arrays of gate instances and constant tables of cell models are part of a
# core region; the values equal those of --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    -e '^SVCORE' -e '^  ' || true
}

nvc --work=woff -a $TESTDIR/regress/svcore_cell1.v \
    -e --rtl-islands=off svcore_cell1 -r 2>&1 | nodebug > off.txt
NVC_SV_CORE_DUMP=1 NVC_SV_CORE_STATS=1 nvc --work=wc \
    -a $TESTDIR/regress/svcore_cell1.v \
    -e --sv-engine=core svcore_cell1 -r > c.raw 2>&1
nodebug < c.raw > c.txt

test $(wc -l < off.txt) -eq 81
diff -u off.txt c.txt

# The instance with its gates and cells is one region
grep -q "^SVCORE: 1 regions (4 blocks)" c.raw
! grep -q "unsupported gate" c.raw
