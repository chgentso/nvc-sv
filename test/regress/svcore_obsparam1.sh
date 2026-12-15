set -xe

# A concurrent assertion message in an instance of a shared module body with
# runtime local parameters, kept as an observer shell of a core region, built
# its VPI parameter list from the shared body's unit shape and crashed

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    -e '^SVCORE' -e '^  ' || true
}

nvc --work=woff -a $TESTDIR/regress/svcore_obsparam1.sv \
    -e --rtl-islands=off svcore_obsparam1 -r 2>&1 | nodebug > off.txt
NVC_SV_CORE_STATS=1 nvc --work=wc \
    -a $TESTDIR/regress/svcore_obsparam1.sv \
    -e --sv-engine=core svcore_obsparam1 -r > c.raw 2>&1
nodebug < c.raw > c.txt

test $(wc -l < off.txt) -eq 1
diff -u off.txt c.txt

grep -q "^SVCORE-SCHED: 2/2 regions ok" c.raw
