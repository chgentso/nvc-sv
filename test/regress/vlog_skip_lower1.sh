set -xe

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_ELAB_MIR

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    -e '^SVSIM' -e '^SVCORE' -e '^  ' || true
}

src=$TESTDIR/regress/vlog_skip_lower1.sv

NVC_JIT_CACHE_DIR="$(pwd)/joff" \
  nvc --work=woff -a $src -e --rtl-islands=off vlog_skip_lower1 -r 2>&1 | nodebug > off.txt
NVC_JIT_CACHE_DIR="$(pwd)/jauto" \
  nvc --work=wauto -a $src -e --sv-engine=auto vlog_skip_lower1 -r 2>&1 | nodebug > auto.txt
diff -u off.txt auto.txt
test $(wc -l < off.txt) -eq 3

rm -rf joff jauto woff wauto
