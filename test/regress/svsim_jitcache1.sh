set -xe

# Chunk functions of --sv-engine=fast compiled at their first call and
# loaded from the JIT cache in a second run (svsim_jitcache1.sv) give the
# output of --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_jitcache1.sv \
    -e --rtl-islands=off svsim_jitcache1 -r 2>&1 | nodebug > off.txt
diff -u $TESTDIR/regress/gold/svsim_jitcache1.txt off.txt

nvc --work=wf -a $TESTDIR/regress/svsim_jitcache1.sv \
    -e --sv-engine=fast svsim_jitcache1

export NVC_JIT_THRESHOLD=1 NVC_JIT_ASYNC=0 NVC_JIT_LOG=1
export NVC_JIT_CACHE_DIR="$(pwd)/jcache"
rm -rf "$NVC_JIT_CACHE_DIR"

nvc --work=wf -r svsim_jitcache1 > cold.raw 2>&1
grep -q 'svsim_chunk.*\[cache miss\]' cold.raw
nvc --work=wf -r svsim_jitcache1 > warm.raw 2>&1
grep -q 'svsim_chunk.*\[cache hit\]' warm.raw

nodebug < cold.raw > cold.txt
nodebug < warm.raw > warm.txt
diff -u off.txt cold.txt
diff -u off.txt warm.txt

# Direct native dispatch resolves the compiled chunk entry point
NVC_SVSIM_TRACE=1 nvc --work=wf -r svsim_jitcache1 > trace.raw 2>&1
grep -q 'svsim: resolved native entry' trace.raw
grep -v '^svsim:' trace.raw | nodebug > trace.txt
diff -u off.txt trace.txt

rm -rf "$NVC_JIT_CACHE_DIR"
