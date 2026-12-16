set -e

# Nets which only the waveform dump reads are fed to it from the state of
# the core engine.  A VPI client which puts, forces, reads and watches such
# nets takes them off that path: every scripted run (WDIR_OPS, see
# test/vpi/vpi_wdirect2.c) must print the same and dump the same as the run
# without the direct feed (NVC_WAVE_DIRECT=0), and the cases that matter
# are also checked against the values the LRM gives.

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_SLCLK
unset NVC_2STATE NVC_SVSIM_RTSTATS NVC_WAVE_DIRECT
export NVC_ACCESS=auto
export TEST_NAME=vpi_wdirect2
export NVC_SV_ENGINE=core

norm() {
  fstdump "$1" | sed '/^\$date/,/^\$end/d' | LC_ALL=C sort -s -k1,1 -k2,2
}

L=--load=$NVC_PLUGIN_PATH/vpi_test.so

# run <name> <engine> <ops>: the same script without and with the direct feed
run() {
  name=$1 engine=$2 ops=$3
  NVC_SV_ENGINE=$engine nvc -a $TESTDIR/regress/wave_direct5.sv -e wdir5
  WDIR_OPS="$ops" NVC_SV_ENGINE=$engine NVC_WAVE_DIRECT=0 \
    nvc -r --wave=off.fst $L wdir5 > off.txt 2>&1
  WDIR_OPS="$ops" NVC_SV_ENGINE=$engine NVC_SV_CORE_STATS=1 \
    nvc -r --wave=on.fst $L wdir5 > on.txt 2>&1
  grep -q PASSED off.txt
  grep -q PASSED on.txt
  grep -v '^SVCORE' off.txt > off.out
  grep -v '^SVCORE' on.txt > on.out
  diff -u off.out on.out
  norm off.fst > off.dump
  norm on.fst > on.dump
  diff -u off.dump on.dump
  cp on.out $name.out
  cp on.txt $name.txt
}

N="l0.d l0.b0 l0.o0 l0.q l1.d l1.q l1.b0 l2.d l2.b0 l3.d l3.b0 l3.q l4.d l4.q l4.o0 bus wide qq ob q0 q1 q8 l0.r l0.inv"
all() {  # all <op> <time>
  o=""; for n in $N; do o="$o$1:$2:wdir5.u.$n;"; done; echo "$o"
}

# Reads in the read only synch phase
run ro core "$(all ro 0)$(all ro 33)$(all ro 55)"

# A read and a force from a value change callback in the step in which the
# net is queued for the dump
run cg core "cg:-1:wdir5.u.l0.q:wdir5.u.l0.inv=;cg:-1:wdir5.u.bus:wdir5.u.l1.d=;cf:-1:wdir5.u.bus:wdir5.u.l3.r=0101"

# Ports of child instances whose bits share the signal of the parent,
# watched and read through the port
run port core "cb:-1:wdir5.u.l1.q;cb:-1:wdir5.u.qq;get:33:wdir5.u.l1.q;get:33:wdir5.u.qq;get:55:wdir5.u.l3.q;cb:20:wdir5.u.q8;get:56:wdir5.u.q8"
