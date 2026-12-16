set -e

# Nets which only the waveform dump reads are fed to it from the state of
# the core engine.  A class method reads such nets by hierarchical name
# (value, event control, wait, force): the lookup of the name takes the net
# off that path, so the output and the dump must equal those of a run
# without the direct feed (NVC_WAVE_DIRECT=0).

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_SLCLK
unset NVC_2STATE NVC_SVSIM_RTSTATS NVC_WAVE_DIRECT
export NVC_SV_ENGINE=core

norm() {
  fstdump "$1" | sed '/^\$date/,/^\$end/d' | LC_ALL=C sort -s -k1,1 -k2,2
}

nvc -a $TESTDIR/regress/wave_direct6.sv -e wdir6

# Every method alone (the net is read first by that method) and all in turn
for sel in -1 1 5 6 9; do
  NVC_WAVE_DIRECT=0 nvc -r --wave=off.fst wdir6 +sel=$sel > off.txt 2>&1
  NVC_SV_CORE_STATS=1 nvc -r --wave=on.fst wdir6 +sel=$sel > on.txt 2>&1
  grep -q 'SVCORE-RT: wave direct nets=[1-9]' on.txt
  grep -v '^SVCORE' off.txt > off.out
  grep -v '^SVCORE' on.txt > on.out
  diff -u off.out on.out
  norm off.fst > off.dump
  norm on.fst > on.dump
  diff -u off.dump on.dump
done

# Something was read
grep -q ' c ' on.out
