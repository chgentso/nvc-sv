set -xe

# Clock bits through slice links seen from VPI (svsim_slclk2.sv,
# test/vpi/svsim_slclk2.c): --sv-engine=fast with and without clock bits
# (NVC_SVSIM_SLCLK=0) equals --sv-engine=islands, and --rtl-islands=off
# but for its repeated value-change callbacks of an unchanged value

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_SLCLK
unset NVC_ACCESS NVC_2STATE NVC_SVSIM_RTSTATS
export TEST_NAME=svsim_slclk2

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    -e '^SVSIM' -e 'loading plugin' || true
}

L=--load=$NVC_PLUGIN_PATH/vpi_test.so

nvc --work=woff -a $TESTDIR/regress/svsim_slclk2.sv \
    -e --rtl-islands=off svsim_slclk2 -r $L 2>&1 | nodebug > off.txt
nvc --work=wisl -a $TESTDIR/regress/svsim_slclk2.sv \
    -e --sv-engine=islands svsim_slclk2 -r $L 2>&1 | nodebug > isl.txt
nvc --work=wf -a $TESTDIR/regress/svsim_slclk2.sv -e --sv-engine=fast \
    svsim_slclk2
NVC_SVSIM_RTSTATS=1 nvc --work=wf -r $L svsim_slclk2 > f.raw 2>&1
nodebug < f.raw > f.txt
NVC_SVSIM_SLCLK=0 nvc --work=wf -r $L svsim_slclk2 2>&1 | nodebug > n.txt

grep -q PASSED f.txt
diff -u isl.txt f.txt
diff -u isl.txt n.txt
grep -v ': change ' off.txt > off2.txt
grep -v ': change ' f.txt > f2.txt
diff -u off2.txt f2.txt

# Clock bits were built; the force of one bit took back the stores of
# every bit of its signal
grep -q '^SVSIM-RT: .* slclk=0/8 ' f.raw
