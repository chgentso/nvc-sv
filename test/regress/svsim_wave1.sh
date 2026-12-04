set -xe

# Waveforms with --sv-engine=fast (svsim_wave1.sv): the whole design used to
# fall back to the RTL islands with --wave; svsim now runs and the VCD,
# including the nets svsim keeps to itself (comb temporaries, registers,
# memories with --dump-arrays, wide and 2-state nets), equals that of
# --rtl-islands=off.  With --include and --access=auto only the dumped
# nets are visible; FST output is checked through fstdump.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_ACCESS NVC_SVSIM_STATS
export NVC_SVSIM_STRICT=1

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
     -e '^SVSIM' -e 'Note: .*visible' -e 'Note: not dumped to the waveform' -e 'writing .* waveform' || true
}
strip_date() { sed '/^\$date/,/^\$end/d' $1 > $2; }

nvc --work=woff -a $TESTDIR/regress/svsim_wave1.sv \
    -e --rtl-islands=off svsim_wave1 \
    -r --wave=off.vcd --format=vcd --dump-arrays 2>&1 | nodebug > off.txt
diff -u $TESTDIR/regress/gold/svsim_wave1.txt off.txt
strip_date off.vcd off.n

nvc --work=wf -a $TESTDIR/regress/svsim_wave1.sv -e --sv-engine=fast \
    svsim_wave1
NVC_SVSIM_STATS=1 nvc --work=wf -r --wave=f.vcd --format=vcd --dump-arrays \
    svsim_wave1 > f.raw 2>&1
grep -q '^SVSIM: WF.SVSIM_WAVE1_CORE#0 svsim' f.raw
nodebug < f.raw > f.txt
diff -u off.txt f.txt
strip_date f.vcd f.n
diff -u off.n f.n

# -e and -r in one command
nvc --work=w1 -a $TESTDIR/regress/svsim_wave1.sv -e --sv-engine=fast \
    svsim_wave1 -r --wave=one.vcd --format=vcd --dump-arrays 2>&1 \
    | nodebug > one.txt
diff -u off.txt one.txt
strip_date one.vcd one.n
diff -u off.n one.n

# Only the included nets (q0, q1), the rest hidden and their dead cones
# skipped
nvc --work=woff -r --wave=offi.vcd --format=vcd --include=':svsim_wave1:q*' \
    svsim_wave1 > /dev/null 2>&1
NVC_SVSIM_RTSTATS=1 nvc --work=wf -r --access=auto --wave=fi.vcd \
    --format=vcd --include=':svsim_wave1:q*' svsim_wave1 > fi.raw 2>&1
grep -q '^SVSIM-RT: .* dead=[1-9][0-9]* hidden=[1-9][0-9]*$' fi.raw
nodebug < fi.raw | grep -v SVSIM > fi.txt
diff -u off.txt fi.txt
strip_date offi.vcd offi.n
strip_date fi.vcd fi.n
diff -u offi.n fi.n
grep -qF ' q1[7:0] ' fi.n
! grep -qF ' s1[' fi.n

# FST
nvc --work=woff -r --wave=off.fst --dump-arrays svsim_wave1 > /dev/null 2>&1
nvc --work=wf -r --wave=f.fst --dump-arrays svsim_wave1 > /dev/null 2>&1
fstdump off.fst | sed '/^\$date/,/^\$end/d' > offf.n
fstdump f.fst | sed '/^\$date/,/^\$end/d' > ff.n
diff -u offf.n ff.n
