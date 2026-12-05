set -xe

# Puts from VPI into bits of a net that continuous assignments write
# (vpi_svsim_dep2.sv, test/vpi/vpi_svsim_dep2.c): every engine gives the
# output of --rtl-islands=off, svsim also without clock bits through slice
# links (NVC_SVSIM_SLCLK=0)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_SLCLK
unset NVC_ACCESS NVC_2STATE NVC_SVSIM_RTSTATS
export TEST_NAME=vpi_svsim_dep2

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    -e '^SVSIM' -e 'loading plugin' || true
}

L=--load=$NVC_PLUGIN_PATH/vpi_test.so
S=$TESTDIR/regress/vpi_svsim_dep2.sv

nvc --work=woff -a $S -e --rtl-islands=off vpi_svsim_dep2 -r $L 2>&1 \
  | nodebug > off.txt
nvc --work=wauto -a $S -e vpi_svsim_dep2 -r $L 2>&1 | nodebug > auto.txt
nvc --work=wisl -a $S -e --sv-engine=islands vpi_svsim_dep2 -r $L 2>&1 \
  | nodebug > isl.txt
nvc --work=wf -a $S -e --sv-engine=fast vpi_svsim_dep2
nvc --work=wf -r $L vpi_svsim_dep2 2>&1 | nodebug > f.txt
NVC_SVSIM_SLCLK=0 nvc --work=wf -r $L vpi_svsim_dep2 2>&1 | nodebug > n.txt

grep -q PASSED off.txt
diff -u off.txt auto.txt
diff -u off.txt isl.txt
diff -u off.txt f.txt
diff -u off.txt n.txt

# The rise of kc[0] at 24 was the edge of u[0].p for the clock edge at 25
grep -q '^31 kc=0000 p=33 n=44$' off.txt
