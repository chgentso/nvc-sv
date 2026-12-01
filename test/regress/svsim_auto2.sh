set -xe

# --sv-engine=auto with -e and -r in one command: test both direct reuse
# of the elaborated model and teardown + re-lowering when -r overrides
# visibility or lowering options; VPI system task calls ($monitor) and
# exported DPI subroutines must work cleanly in both modes.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_STATS
unset NVC_SV_AUTO_MIN_PROCS NVC_SV_AUTO_MAX_KERNEL

src=$TESTDIR/regress/svsim_auto2.sv
lib=$NVC_PLUGIN_PATH/dpi_test.so

run() {
  local tag=$1; shift
  env "$@" >$tag.raw 2>&1
  grep -v -e '^\*\* Debug:' -e '^SVSIM' $tag.raw > $tag.txt || true
}

run o nvc --work=wo -a $src -e --rtl-islands=off svsim_auto2 -r --sv-lib=$lib
cat auto2_1.out auto2_2.out >> o.txt
grep -q '^svsim_auto2.b bump=203' o.txt
grep -q '^t=35 q2=1' o.txt
grep -q '^svsim_auto2.a t=35 q=1' o.txt

# Direct -e -r reuse with --sv-engine=auto choosing svsim
run i NVC_SVSIM_STATS=1 NVC_SV_AUTO_MIN_PROCS=1 NVC_SV_AUTO_MAX_KERNEL=100 \
    nvc --work=wi -a $src -e --sv-engine=auto svsim_auto2 -r --sv-lib=$lib
cat auto2_1.out auto2_2.out >> i.txt
grep -q '^SVSIM: WI.SVSIM_AUTO2#0 svsim' i.raw
diff -u o.txt i.txt

# Fallback teardown and reheat when -r changes visibility (--access=full)
run f NVC_SVSIM_STATS=1 NVC_SV_AUTO_MIN_PROCS=1 NVC_SV_AUTO_MAX_KERNEL=100 \
    nvc --work=wf -a $src -e --sv-engine=auto svsim_auto2 \
    -r --access=full --sv-lib=$lib
cat auto2_1.out auto2_2.out >> f.txt
grep -q '^SVSIM: WF.SVSIM_AUTO2#0 svsim' f.raw
diff -u o.txt f.txt

# Fallback teardown and reheat when -r switches to --no-island-fast
run s NVC_SVSIM_STATS=1 NVC_SV_AUTO_MIN_PROCS=1 NVC_SV_AUTO_MAX_KERNEL=100 \
    nvc --work=ws -a $src -e --sv-engine=auto svsim_auto2 \
    -r --no-island-fast --sv-lib=$lib
cat auto2_1.out auto2_2.out >> s.txt
grep -q '^SVSIM: WS.SVSIM_AUTO2#0 islands' s.raw
diff -u o.txt s.txt
