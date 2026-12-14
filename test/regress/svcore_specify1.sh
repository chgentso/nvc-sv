set -xe

# A specify block with only zero paths and zero timing-check limits does not
# keep a cell out of a core region; a module path with a delay does.  The
# values equal those of --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    -e '^SVCORE' -e '^  ' || true
}

nvc --work=woff -a $TESTDIR/regress/svcore_specify1.v \
    -e --rtl-islands=off svcore_specify1 -r 2>&1 | nodebug > off.txt
NVC_SV_CORE_DUMP=1 nvc --work=wc -a $TESTDIR/regress/svcore_specify1.v \
    -e --sv-engine=core svcore_specify1 -r > c.raw 2>&1
nodebug < c.raw > c.txt

test -s off.txt
diff -u off.txt c.txt

grep -q "^SVCORE: 1 regions (2 blocks)" c.raw
grep -q "disqualified-by-reason.*specify.*DCELL" c.raw
! grep -q "disqualified-by-reason.*ZCELL" c.raw
