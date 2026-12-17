set -xe

# Time-zero guard of always @ blocks reading nets driven from cells left
# to the kernel: the values equal --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    -e '^SVCORE' -e '^  ' || true
}

nvc --work=woff -a $TESTDIR/regress/svcore_portinit1.sv \
    -e --rtl-islands=off svcore_portinit1 -r 2>&1 | nodebug | sort > off.txt
NVC_SV_CORE_STATS=1 nvc --work=wc -a $TESTDIR/regress/svcore_portinit1.sv \
    -e --sv-engine=core svcore_portinit1 -r > c.raw 2>&1
nodebug < c.raw | sort > c.txt

cat > want.txt <<'EOS'
0 o2=1
1000 o5=1
1000 o7=1
1500 o3=1
2000 o9=1
2500 o1=1
2500 o6=1
500 o4=1
EOS
diff -u want.txt off.txt
diff -u off.txt c.txt

grep -q "^SVCORE-RT: regions=[1-9]" c.raw
