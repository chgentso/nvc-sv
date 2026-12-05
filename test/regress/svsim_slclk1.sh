set -xe

# Clock bits through slice links (svsim_slclk1.sv, svsim_build_slclk): the
# output of --sv-engine=fast equals that of --rtl-islands=off and of
# --sv-engine=islands, with and without clock bits (NVC_SVSIM_SLCLK=0),
# with a wave dump, and with 2-state semantics (NVC_2STATE=all, compared
# with clock bits off)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_SLCLK
unset NVC_ACCESS NVC_2STATE NVC_SVSIM_RTSTATS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    -e '^SVSIM' -e 'not dumped to the waveform' || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_slclk1.sv \
    -e --rtl-islands=off svsim_slclk1 -r 2>&1 | nodebug > off.txt
nvc --work=wisl -a $TESTDIR/regress/svsim_slclk1.sv \
    -e --sv-engine=islands svsim_slclk1 -r 2>&1 | nodebug > isl.txt
nvc --work=wf -a $TESTDIR/regress/svsim_slclk1.sv -e --sv-engine=fast \
    svsim_slclk1
NVC_SVSIM_RTSTATS=1 nvc --work=wf -r svsim_slclk1 > f.raw 2>&1
nodebug < f.raw > f.txt
NVC_SVSIM_SLCLK=0 nvc --work=wf -r svsim_slclk1 2>&1 | nodebug > n.txt
NVC_SVSIM_RTSTATS=1 nvc --work=wf -r --wave=w.fst svsim_slclk1 > w.raw 2>&1
nodebug < w.raw > w.txt
NVC_SVSIM_SLCLK=0 nvc --work=wf -r --wave=wn.fst svsim_slclk1 > /dev/null 2>&1
fstdump w.fst | grep -v -e '^\$date' -e '^\$version' > w.dump
fstdump wn.fst | grep -v -e '^\$date' -e '^\$version' > wn.dump

diff -u off.txt isl.txt
diff -u off.txt f.txt
diff -u off.txt n.txt
diff -u off.txt w.txt
diff -u wn.dump w.dump
grep -q 'u\[2\].w.clk ' w.dump

# Clock bits were built; the forced ones took back their stores, the
# others kept none (also with a wave dump)
grep -q '^SVSIM-RT: .* slclk=1[0-9]/20 ' f.raw
grep -q '^SVSIM-RT: .* slclk=1[0-9]/20 ' w.raw

NVC_2STATE=all nvc --work=w2 -a $TESTDIR/regress/svsim_slclk1.sv \
    -e --sv-engine=fast svsim_slclk1
NVC_2STATE=all NVC_SVSIM_RTSTATS=1 nvc --work=w2 -r svsim_slclk1 > f2.raw 2>&1
NVC_2STATE=all NVC_SVSIM_SLCLK=0 nvc --work=w2 -r svsim_slclk1 2>&1 \
    | nodebug > n2.txt
nodebug < f2.raw > f2.txt
diff -u n2.txt f2.txt
grep -q '^SVSIM-RT: .* slclk=[1-9][0-9]*/20 ' f2.raw
