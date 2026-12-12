set -xe

# The mark exit of a chunk function of --sv-engine=fast takes its
# arguments in registers (svsim_mark1.sv): the compiled chunk has no
# memory-dirty store of the TLAB before a mark call, and the output equals
# that of --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_RUN

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_mark1.sv \
    -e --rtl-islands=off svsim_mark1 -r 2>&1 | nodebug > off.txt
nvc --work=wf -a $TESTDIR/regress/svsim_mark1.sv -e --sv-engine=fast svsim_mark1
NVC_LLVM_VERBOSE=svsim_chunk NVC_JIT_CACHE=0 NVC_JIT_ASYNC=0 \
    NVC_JIT_THRESHOLD=1 nvc --work=wf -r svsim_mark1 2>&1 | nodebug > f.txt
diff -u off.txt f.txt

# Without the LLVM back end there is no IR to look at
ls *svsim_chunk*.final.ll > /dev/null 2>&1 || exit 0

grep -q 'void @nvc.svsim_mark_fast(' *svsim_chunk*.final.ll
! grep -q 'ptr %tlab, i64 16' *svsim_chunk*.final.ll
