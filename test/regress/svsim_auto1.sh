set -xe

# --sv-engine=auto chooses svsim or the RTL islands for each top-level
# Verilog subtree (u_big, u_noisy, u_wide below svsim_auto1); the top-level
# module follows a subtree that runs in svsim.  The thresholds are
# lowered with NVC_SV_AUTO_* so that each reason is seen in a small
# design.  The output never changes.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_STATS
unset NVC_SV_AUTO_MIN_PROCS NVC_SV_AUTO_MIN_FF NVC_SV_AUTO_MIN_GROUPS
unset NVC_SV_AUTO_MAX_KERNEL NVC_SV_AUTO_MAX_CUT NVC_SV_AUTO_MIN_WIDE
unset NVC_SV_AUTO_WIDE_PER_PROC

# Debug builds report code sizes; delta numbers may differ between engines
run() {
  local tag=$1; shift
  env "$@" >$tag.raw 2>&1
  grep -v -e '^\*\* Debug:' -e '^SVSIM' $tag.raw \
    | sed -E 's/(ns|ms)\+[0-9]+:/\1:/' > $tag.txt || true
}

src=$TESTDIR/regress/svsim_auto1.sv

nvc --work=wo -a $src -e --rtl-islands=off svsim_auto1
nvc --work=wa -a $src -e --sv-engine=auto svsim_auto1
run o nvc --work=wo -r svsim_auto1
grep -q '^end sum=1f cnt=17 x=522d8fe1cbb41679' o.txt

# Default thresholds: the design is far too small for svsim
run d NVC_SVSIM_STATS=1 nvc --work=wa -r svsim_auto1
grep -q '^SVSIM-AUTO: WA.svsim_auto1.u_big (WA.AUTO1_BIG#0) -> islands: small' \
  d.raw
grep -q '^SVSIM-AUTO: WA.svsim_auto1 (WA.SVSIM_AUTO1#0) -> islands: small' \
  d.raw
! grep -q ' svsim (' d.raw
diff -u o.txt d.txt

# Size: u_big runs in svsim (with the top-level module), u_noisy has a
# process with a delay that stays in the kernel, u_wide is mostly ports
run s NVC_SVSIM_STATS=1 NVC_SV_AUTO_MIN_PROCS=4 nvc --work=wa -r svsim_auto1
grep -q '^SVSIM-AUTO: WA.svsim_auto1.u_big (WA.AUTO1_BIG#0) -> svsim: size;' \
  s.raw
grep -q '^SVSIM-AUTO: WA.svsim_auto1.u_noisy (WA.AUTO1_NOISY#0) -> islands: 20.00% of the processes stay in the kernel' s.raw
grep -q '^SVSIM-AUTO: WA.svsim_auto1.u_wide (WA.AUTO1_WIDE#0) -> islands: the ports are 66.67% of the net bits' s.raw
grep -q '^SVSIM-AUTO: WA.svsim_auto1 (WA.SVSIM_AUTO1#0) -> svsim: a subtree below runs in svsim;' s.raw
grep -q '^SVSIM: WA.AUTO1_BANK#0 svsim (4 cones)$' s.raw
grep -q '^SVSIM: WA.AUTO1_NOISY#0 islands (auto)$' s.raw
grep -q '^SVSIM: WA.AUTO1_WIDE#0 islands (auto)$' s.raw
diff -u o.txt s.txt

# Clock groups: 21 flip-flops behind four gated clocks (7 groups)
run g NVC_SVSIM_STATS=1 NVC_SV_AUTO_MIN_PROCS=1e6 NVC_SV_AUTO_MIN_FF=8 \
    NVC_SV_AUTO_MIN_GROUPS=0.2 nvc --work=wa -r svsim_auto1
grep -q '^SVSIM-AUTO: WA.svsim_auto1.u_big (WA.AUTO1_BIG#0) -> svsim: clock groups; instances=9 procs=26 eligible=26 ff=21 groups=7 ' g.raw
grep -q '^SVSIM-AUTO: WA.svsim_auto1.u_wide (WA.AUTO1_WIDE#0) -> islands: below' \
  g.raw
diff -u o.txt g.txt

# Wide datapath: u_big has a 256-bit history register
run w NVC_SVSIM_STATS=1 NVC_SV_AUTO_MIN_PROCS=60 NVC_SV_AUTO_MIN_FF=1e6 \
    NVC_SV_AUTO_MIN_WIDE=200 NVC_SV_AUTO_WIDE_PER_PROC=8 \
    nvc --work=wa -r svsim_auto1
grep -q '^SVSIM-AUTO: WA.svsim_auto1.u_big (WA.AUTO1_BIG#0) -> svsim: wide datapath;' w.raw
grep -q '^SVSIM-AUTO: WA.svsim_auto1.u_wide (WA.AUTO1_WIDE#0) -> islands: small' \
  w.raw
diff -u o.txt w.txt

# Elaboration and run in one command: the elaboration lowers for the
# islands, then the design is lowered again for the chosen engines
run c NVC_SVSIM_STATS=1 NVC_SV_AUTO_MIN_PROCS=4 NVC_SV_ENGINE=auto \
    nvc --work=wc -a $src -e svsim_auto1 -r
grep -q '^SVSIM-AUTO: WC.svsim_auto1.u_big (WC.AUTO1_BIG#0) -> svsim: size;' \
  c.raw
grep -q '^SVSIM: WC.AUTO1_BANK#0 svsim (4 cones)$' c.raw
diff -u o.txt c.txt
run c2 NVC_SVSIM_STATS=1 nvc --work=wc2 -a $src -e --sv-engine=auto \
    svsim_auto1 -r
! grep -q ' svsim (' c2.raw
diff -u o.txt c2.txt

# --stats prints the choices too
run t NVC_SV_AUTO_MIN_PROCS=4 nvc --work=wa -r --stats svsim_auto1
grep -q '^SVSIM-AUTO: WA.svsim_auto1.u_big (WA.AUTO1_BIG#0) -> svsim: size;' \
  t.raw

# The engine comes from the library: auto in the run's environment does
# not change a design elaborated for the islands
run i NVC_SVSIM_STATS=1 NVC_SV_ENGINE=auto NVC_SV_AUTO_MIN_PROCS=4 \
    nvc --work=wo -r svsim_auto1
! grep -q '^SVSIM' i.raw

# A bad threshold is an error
! NVC_SV_AUTO_MIN_PROCS=many nvc --work=wa -r svsim_auto1 > bad.txt 2>&1
grep -q "invalid value 'many' for NVC_SV_AUTO_MIN_PROCS" bad.txt
