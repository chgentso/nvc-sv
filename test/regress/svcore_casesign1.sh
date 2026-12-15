set -xe

# The selector of a case statement is evaluated at its own width and sign,
# then extended to the common width: the values equal --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* ' -e '^   Initial procedure' -e '^SVCORE' -e '^  ' || true
}

nvc --work=woff -a $TESTDIR/regress/svcore_casesign1.v \
    -e --rtl-islands=off svcore_casesign1 -r 2>&1 | nodebug > off.txt
NVC_SV_CORE_DUMP=1 nvc --work=wc -a $TESTDIR/regress/svcore_casesign1.v \
    -e --sv-engine=core svcore_casesign1 -r > c.raw 2>&1
nodebug < c.raw > c.txt

cat off.txt
diff -u off.txt c.txt

# the block is in a core region and the case selector changed the output
grep -q "^SVCORE: 1 regions" c.raw
grep -q "^A 5 7" c.txt
