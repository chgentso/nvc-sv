set -xe

# An always @* sensitive to a memory word is woken by writes to the memory:
# the values equal --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* ' -e '^   Initial procedure' -e '^SVCORE' -e '^  ' || true
}

nvc --work=woff -a $TESTDIR/regress/svcore_memsens1.v \
    -e --rtl-islands=off svcore_memsens1 -r 2>&1 | nodebug > off.txt
NVC_SV_CORE_DUMP=1 nvc --work=wc -a $TESTDIR/regress/svcore_memsens1.v \
    -e --sv-engine=core svcore_memsens1 -r > c.raw 2>&1
nodebug < c.raw > c.txt

cat off.txt
diff -u off.txt c.txt

# the block is in a core region
grep -q "^SVCORE: 1 regions" c.raw
