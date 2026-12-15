set -xe

# The first change of a signal at time zero is not a timing check event,
# unless --strict-timing-checks (or NVC_STRICT_TIMING_CHECKS=1): the same in
# the kernel, the RTL islands, the fast engine, svsim and the core engine
# (vlog_tcheck_t0init4.sv)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_2STATE
unset NVC_STRICT_TIMING_CHECKS NVC_SV_AUTO_MIN_PROCS NVC_SV_AUTO_MAX_KERNEL
unset NVC_SV_AUTO_MAX_CUT

top=vlog_tcheck_t0init4

# run NAME ENV... -- ELAB-OPTION...
run() {
  name=$1; shift
  envs=
  while [ "$1" != "--" ]; do envs="$envs $1"; shift; done
  shift
  nvc --work=$name -a $TESTDIR/regress/$top.sv
  env $envs nvc --work=$name -e "$@" $top
  env $envs NVC_SVSIM_STATS=1 NVC_SV_CORE_STATS=1 nvc --work=$name -r $top \
      > $name.txt 2>&1 || true
  env $envs nvc --work=$name -r --strict-timing-checks $top \
      > $name.s.txt 2>&1 || true
  env $envs NVC_STRICT_TIMING_CHECKS=1 nvc --work=$name -r $top \
      > $name.e.txt 2>&1 || true
  env $envs nvc --strict-timing-checks --work=$name -r $top \
      > $name.g.txt 2>&1 || true
  grep -q 'net=0 var=0 bit=0' $name.txt
  grep -q 'net=1 var=1 bit=1' $name.s.txt
  grep -q 'net=1 var=1 bit=1' $name.e.txt
  grep -q 'net=1 var=1 bit=1' $name.g.txt
}

run auto NVC_X=1 --
run isl NVC_SV_ENGINE=islands --
run fast NVC_SV_ENGINE=fast --
run off NVC_X=1 -- --rtl-islands=off
run all NVC_X=1 -- --2state=all

# svsim runs drv, and the core engine has a region
run svs NVC_SV_ENGINE=auto NVC_SV_AUTO_MIN_PROCS=1 NVC_SV_AUTO_MAX_KERNEL=100 \
    NVC_SV_AUTO_MAX_CUT=100 --
grep -q 'SVSIM: .*DRV#0 svsim' svs.txt

run core NVC_SV_ENGINE=core --
grep -q '^SVCORE-RT: regions=1 ' core.txt
