set -xe

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_ELAB_MIR

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    -e '^SVCORE' -e '^  ' || true
}

src=$TESTDIR/regress/svcore_par1.sv

NVC_LOWER_THREADS=1 NVC_JIT_CACHE_DIR="$(pwd)/j1" \
  nvc --work=w1 -a $src -e --sv-engine=core svcore_par1 -r 2>&1 | nodebug > serial.txt
NVC_LOWER_THREADS=4 NVC_JIT_CACHE_DIR="$(pwd)/j4" \
  nvc --work=w4 -a $src -e --sv-engine=core svcore_par1 -r 2>&1 | nodebug > par.txt
diff -u serial.txt par.txt
test $(wc -l < par.txt) -eq 12

# Standalone -e persists and releases the MIR; a later -r reloads it
NVC_LOWER_THREADS=4 NVC_JIT_CACHE_DIR="$(pwd)/jrel" \
  nvc --work=wrel -a $src -e --sv-engine=core svcore_par1
test -f wrel/WREL.SVCORE_PAR1.elab.mir
NVC_JIT_CACHE_DIR="$(pwd)/jrel" \
  nvc --work=wrel -r svcore_par1 2>&1 | nodebug > rel.txt
diff -u serial.txt rel.txt

rm -rf j1 j4 jrel w1 w4 wrel
