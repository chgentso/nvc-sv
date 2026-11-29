set -xe

# Chunk functions of --sv-engine=fast (svsim_chunk2.sv): thirteen cones
# of about 600 nodes are split over several chunk functions, each below
# the size above which the JIT compiles without optimisation (32768 JIT
# instructions); the output equals that of --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_chunk2.sv \
    -e --rtl-islands=off svsim_chunk2 -r 2>&1 | nodebug > off.txt
NVC_JIT_CACHE=0 NVC_JIT_LOG=1 nvc --work=wf \
    -a $TESTDIR/regress/svsim_chunk2.sv -e --sv-engine=fast svsim_chunk2 \
    -r > f.raw 2>&1

nodebug < f.raw > f.txt
diff -u $TESTDIR/regress/gold/svsim_chunk2.txt off.txt
diff -u off.txt f.txt

grep -o 'SC2_DUT#0\.\$svsim_chunk[0-9]*: [0-9]* instructions' f.raw > sizes.txt
test $(wc -l < sizes.txt) -gt 1
awk '$2 + 0 > 32768 { print "too large: " $0; bad = 1 } END { exit bad }' \
    sizes.txt
