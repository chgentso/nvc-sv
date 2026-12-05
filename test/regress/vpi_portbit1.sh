set -xe

# One-bit ports of the elements of an array of instances seen from VPI
# (vpi_portbit1.sv, test/vpi/vpi_portbit1.c): the default engine,
# --sv-engine=fast with and without clock bits through slice links
# (NVC_SVSIM_SLCLK=0) give the output of --sv-engine=islands, and
# --rtl-islands=off too but for its repeated value-change callbacks of an
# unchanged value

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_SLCLK
unset NVC_ACCESS NVC_2STATE NVC_SVSIM_RTSTATS
export TEST_NAME=vpi_portbit1

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    -e '^SVSIM' -e 'loading plugin' || true
}

L=--load=$NVC_PLUGIN_PATH/vpi_test.so
S=$TESTDIR/regress/vpi_portbit1.sv

nvc --work=woff -a $S -e --rtl-islands=off vpi_portbit1 -r $L 2>&1 \
  | nodebug > off.txt
nvc --work=wauto -a $S -e vpi_portbit1 -r $L 2>&1 | nodebug > auto.txt
nvc --work=wisl -a $S -e --sv-engine=islands vpi_portbit1 -r $L 2>&1 \
  | nodebug > isl.txt
nvc --work=wf -a $S -e --sv-engine=fast vpi_portbit1
nvc --work=wf -r $L vpi_portbit1 2>&1 | nodebug > f.txt
NVC_SVSIM_SLCLK=0 nvc --work=wf -r $L vpi_portbit1 2>&1 | nodebug > n.txt

grep -q PASSED off.txt
grep -q PASSED isl.txt
diff -u isl.txt auto.txt
diff -u isl.txt f.txt
diff -u isl.txt n.txt
grep -v ': change ' off.txt > off2.txt
grep -v ': change ' isl.txt > isl2.txt
diff -u off2.txt isl2.txt
