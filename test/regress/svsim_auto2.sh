set -xe

# --sv-engine=auto with -e and -r in one command: when the engines chosen
# differ from the ones the elaboration lowered the design for, the run
# lowers it again; the VPI system task calls ($monitor) and the exported
# DPI subroutines bound before must not be used then

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_STATS
unset NVC_SV_AUTO_MIN_PROCS NVC_SV_AUTO_MAX_KERNEL NVC_SV_AUTO_MIN_GUESS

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

# Lowered for svsim, runs in the islands
run s NVC_SVSIM_STATS=1 NVC_SV_AUTO_MIN_GUESS=1 \
    nvc --work=ws -a $src -e --sv-engine=auto svsim_auto2 -r --sv-lib=$lib
cat auto2_1.out auto2_2.out >> s.txt
grep -q 'module bodies that run in the RTL islands were lowered for svsim' s.raw
diff -u o.txt s.txt

# Lowered for the islands, runs in svsim
run i NVC_SVSIM_STATS=1 NVC_SV_AUTO_MIN_PROCS=1 NVC_SV_AUTO_MAX_KERNEL=100 \
    nvc --work=wi -a $src -e --sv-engine=auto svsim_auto2 -r --sv-lib=$lib
cat auto2_1.out auto2_2.out >> i.txt
grep -q 'module bodies that run in svsim were lowered for the RTL islands' i.raw
grep -q '^SVSIM: WI.SVSIM_AUTO2#0 svsim' i.raw
diff -u o.txt i.txt
