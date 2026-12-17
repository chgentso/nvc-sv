set -xe

# Combinational bodies run in svsim chunk functions with --sv-engine=fast:
# reports and values equal those of --rtl-islands=off per time step (the
# output has no delta numbers), and NVC_SVSIM_STATS=1 shows each body
# taken over

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

# Debug builds report code sizes; the $finish note names the source path
nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_comb1.sv \
    -e --rtl-islands=off svsim_comb1 -r 2>&1 | nodebug > off.txt
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_comb1.sv \
    -e --sv-engine=fast svsim_comb1 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
diff -u $TESTDIR/regress/gold/svsim_comb1.txt off.txt
# The order of lines inside a time step may differ where IEEE 1800 leaves
# the order of processes open (every line starts with the time): the
# lines are compared as sets
(LC_ALL=C sort off.txt) > ps1.tmp || true
(LC_ALL=C sort f.txt) > ps2.tmp || true
diff -u ps1.tmp ps2.tmp

for m in C_ALU C_DEC C_WIDE C_CHAIN C_INC; do
  grep -q "^SVSIM: WF.$m#0 svsim (" f.raw
done
