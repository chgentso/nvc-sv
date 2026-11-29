set -xe

# Kernel copies of large memories given back after reset
# (svsim_memrel1.sv, svsim_mem_release): output equal to --rtl-islands=off
# with and without the release (NVC_ISLAND_MEM_RELEASE=0); the RAM read by
# hierarchical name keeps its kernel copy

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_ISLAND_MEM_RELEASE
unset NVC_ISLAND_MEM_RELEASE_MIN

# Debug builds report garbage collections during the initialisation of
# the large memories, with the instance and process after each line
nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
       -e "^   Instance '" -e '^   Process (init)' || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_memrel1.sv \
    -e --rtl-islands=off svsim_memrel1 -r 2>&1 | nodebug > off.txt
nvc --work=wf -a $TESTDIR/regress/svsim_memrel1.sv -e --sv-engine=fast \
    svsim_memrel1
NVC_SVSIM_RTSTATS=1 nvc --work=wf -r svsim_memrel1 2>&1 | nodebug > f.raw
NVC_SVSIM_RTSTATS=1 NVC_ISLAND_MEM_RELEASE=0 nvc --work=wf -r svsim_memrel1 \
    2>&1 | nodebug > n.raw

grep -v '^SVSIM' f.raw > f.txt
grep -v '^SVSIM' n.raw > n.txt
diff -u $TESTDIR/regress/gold/svsim_memrel1.txt off.txt
diff -u off.txt f.txt
diff -u off.txt n.txt

grep -q '^SVSIM-RT: .* memrel=2 ' f.raw
grep -q '^SVSIM-RT: .* memrel=0 ' n.raw
