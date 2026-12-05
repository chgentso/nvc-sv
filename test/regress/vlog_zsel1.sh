set -xe

# A z bit selected by a variable index reads as z in every engine

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=w -a $TESTDIR/regress/vlog_zsel1.v

for opt in "" --sv-engine=islands --sv-engine=fast --rtl-islands=off; do
  nvc --work=w -e $opt vlog_zsel1 -r 2>&1 | nodebug > out.txt
  diff -u $TESTDIR/regress/gold/vlog_zsel1.txt out.txt
done
