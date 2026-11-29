set -xe

# Late $writememh/$readmemh on memories whose kernel copy svsim gives back
# (svsim_memrel2.sv, svsim_mem_release): output and written files equal
# to --rtl-islands=off, with and without the release

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_ISLAND_MEM_RELEASE
export NVC_ISLAND_MEM_RELEASE_MIN=4096   # Memories of 96 KiB (ASan time)

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
       -e "^   Instance '" -e '^   Process (init)' || true
}

printf 'a1\nb2\n' > in.hex

run() {
  mkdir -p $1
  (cd $1 && cp ../in.hex . && shift && "$@" 2>&1 | nodebug > out.txt)
}

nvc --work=woff -a $TESTDIR/regress/svsim_memrel2.sv \
    -e --rtl-islands=off svsim_memrel2
run off nvc --work=../woff -r svsim_memrel2
nvc --work=wf -a $TESTDIR/regress/svsim_memrel2.sv -e --sv-engine=fast \
    svsim_memrel2
NVC_SVSIM_RTSTATS=1 run f nvc --work=../wf -r svsim_memrel2
NVC_SVSIM_RTSTATS=1 NVC_ISLAND_MEM_RELEASE=0 run n nvc --work=../wf \
    -r svsim_memrel2

for d in f n; do
  grep -v '^SVSIM' $d/out.txt > $d/out2.txt
  diff -u off/out.txt $d/out2.txt
  for h in u0 u1 u2 u2b; do
    diff -u off/$h.hex $d/$h.hex
  done
done

grep -q '^7c$' off/u2.hex
grep -q '^SVSIM-RT: .* memrel=1 ' f/out.txt
grep -q '^SVSIM-RT: .* memrel=0 ' n/out.txt
