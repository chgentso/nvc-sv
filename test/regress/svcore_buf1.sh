set -xe

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

NVC_SV_CORE_DUMP=1 nvc -a $TESTDIR/regress/svcore_buf1.v \
    -e --sv-engine=core svcore_buf1 -r > c.raw 2>&1
grep -E '^[01xz] ' c.raw > c.txt

cat > want.txt <<'END'
0 0 1
z x x
x x x
1 1 0
END
diff -u want.txt c.txt

grep -q "^SVCORE: 1 regions (1 blocks)" c.raw
