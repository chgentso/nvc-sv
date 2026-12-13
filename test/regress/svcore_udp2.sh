set -xe

# Sequential UDPs are state of a core region: edge and level rows,
# the * column, initial values, x and z inputs, as in the
# kernel.  The values equal those of --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    -e '^SVCORE' -e '^  ' || true
}

nvc --work=woff -a $TESTDIR/regress/svcore_udp2.v \
    -e --rtl-islands=off svcore_udp2 -r 2>&1 | nodebug > off.txt
NVC_SV_CORE_DUMP=1 nvc --work=wc -a $TESTDIR/regress/svcore_udp2.v \
    -e --sv-engine=core svcore_udp2 -r > c.raw 2>&1
nodebug < c.raw > c.txt

test $(wc -l < off.txt) -eq 400
diff -u off.txt c.txt

# The instance with its four primitives is one region
grep -q "^SVCORE: 1 regions (5 blocks)" c.raw
! grep -q "disqualified-by-reason.*x udp" c.raw
