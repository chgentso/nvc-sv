set -e

# Nets which only the waveform dump reads are fed to it from the state of
# the core engine.  A VPI client which reads and watches such
# nets (vpi_wdirect1.sv, test/vpi/vpi_wdirect1.c; puts and forces are in
# vpi_wdirect2) takes them off that path:
# it must see the same values as without the direct path
# (NVC_WAVE_DIRECT=0) and the dump must be the same.

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_SLCLK
unset NVC_2STATE NVC_SVSIM_RTSTATS NVC_WAVE_DIRECT
# Nets nothing names stay hidden: the core engine keeps them to itself
export NVC_ACCESS=auto
export NVC_SV_ENGINE=core
export TEST_NAME=vpi_wdirect1

norm() {
  fstdump "$1" | sed '/^\$date/,/^\$end/d' | LC_ALL=C sort -s -k1,1 -k2,2
}

L=--load=$NVC_PLUGIN_PATH/vpi_test.so

nvc -a $TESTDIR/regress/vpi_wdirect1.sv -e vpi_wdirect1

NVC_WAVE_DIRECT=0 nvc -r --wave=off.fst $L vpi_wdirect1 > off.txt 2>&1
NVC_SV_CORE_STATS=1 nvc -r --wave=on.fst $L vpi_wdirect1 > on.txt 2>&1

grep -q PASSED off.txt
grep -q PASSED on.txt

# The core engine ran the design and fed some nets to the dump
grep -q 'SVCORE-RT: wave direct nets=[1-9]' on.txt

norm off.fst > off.dump
norm on.fst > on.dump
diff -u off.dump on.dump
