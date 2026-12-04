set -xe

# --2state with --sv-engine=fast (svsim_2state1.sv): the nets svsim runs
# are 2-state, as in the RTL islands with the same option (x literals,
# undriven nets, x inputs and uninitialised memory rows read as 0; a value
# forced with unknown bits is forced as 2-state), and svsim keeps no
# unknown planes for them.  The output and the VCD equal those of the
# islands with --2state, and with --2state=all those of --rtl-islands=off
# too; VPI reads, puts, forces and releases agree with the islands.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_ACCESS NVC_SVSIM_STATS
export NVC_SVSIM_STRICT=1

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
     -e '^SVSIM' -e 'writing .* waveform' -e 'loading plugin' \
     -e 'Note: not dumped to the waveform' || true
}
strip_date() { sed '/^\$date/,/^\$end/d' $1 > $2; }

run() {
  local w=$1; shift
  nvc --work=$w -a $TESTDIR/regress/svsim_2state1.sv -e "$@" svsim_2state1 \
      -r --wave=$w.vcd --format=vcd --dump-arrays 2>&1 | nodebug > $w.txt
  strip_date $w.vcd $w.n
}

run i2 --2state
run f2 --2state --sv-engine=fast
diff -u $TESTDIR/regress/gold/svsim_2state1.txt i2.txt
diff -u i2.txt f2.txt
diff -u i2.n f2.n

run oa --2state=all --rtl-islands=off
run fa --2state=all --sv-engine=fast
diff -u i2.txt oa.txt
diff -u oa.txt fa.txt
diff -u oa.n fa.n

# The design runs in svsim, every net 2-state: no B planes
NVC_SVSIM_STATS=1 NVC_SVSIM_RTSTATS=1 nvc --work=f2 -r svsim_2state1 \
    > f2s.txt 2>&1
grep -q '^SVSIM: F2.S2T_CORE#0 svsim' f2s.txt
grep -q '^SVSIM-RT: .* planes=2 ' f2s.txt
nvc --work=f4 -a $TESTDIR/regress/svsim_2state1.sv -e --sv-engine=fast \
    svsim_2state1
NVC_SVSIM_RTSTATS=1 nvc --work=f4 -r svsim_2state1 > f4s.txt 2>&1
grep -q '^SVSIM-RT: .* planes=4 ' f4s.txt

# VPI applications under --2state: the same log as the islands
for t in vpi_island2 vpi_island4 vpi_island5; do
  for e in islands fast; do
    nvc --work=w_${t}_$e -a $TESTDIR/regress/$t.sv -e --2state \
        --sv-engine=$e $t
    TEST_NAME=$t nvc --work=w_${t}_$e -r \
        --load=$NVC_PLUGIN_PATH/vpi_test.so $t 2>&1 | nodebug > ${t}_$e.log
  done
  diff -u ${t}_islands.log ${t}_fast.log
done
