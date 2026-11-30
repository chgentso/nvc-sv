set -xe

# --sv-engine=auto chooses svsim or the RTL islands for each top-level
# Verilog subtree (u_big, u_noisy, u_wide below svsim_auto1); the top-level
# module follows a subtree that runs in svsim and small subtrees follow
# the top-level module.  The choice is made when the design is elaborated
# and kept in the library: the run does not choose again.  The thresholds
# are lowered with NVC_SV_AUTO_* so that each reason is seen in a small
# design.  The output never changes.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_STATS
unset NVC_SV_AUTO_MIN_PROCS NVC_SV_AUTO_MIN_FF NVC_SV_AUTO_MIN_GROUPS
unset NVC_SV_AUTO_MAX_KERNEL NVC_SV_AUTO_MAX_CUT NVC_SV_AUTO_MIN_WIDE
unset NVC_SV_AUTO_WIDE_PER_PROC NVC_SV_AUTO_MID_PROCS NVC_SV_AUTO_MANY_FF
unset NVC_SV_AUTO_MIN_GUESS

# Debug builds report code sizes; delta numbers may differ between engines
run() {
  local tag=$1; shift
  env "$@" >$tag.raw 2>&1
  grep -v -e '^\*\* Debug:' -e '^SVSIM' $tag.raw \
    | sed -E 's/(ns|ms)\+[0-9]+:/\1:/' > $tag.txt || true
}

src=$TESTDIR/regress/svsim_auto1.sv

nvc --work=wo -a $src -e --rtl-islands=off svsim_auto1
nvc --work=wa -a $src
run o nvc --work=wo -r svsim_auto1
grep -q '^end sum=1f cnt=17 x=522d8fe1cbb41679' o.txt

# Default thresholds: the design is far too small for svsim; the small
# subtrees follow the top-level module
run de NVC_SVSIM_STATS=1 nvc --work=wa -e --sv-engine=auto svsim_auto1
grep -q '^SVSIM-AUTO: WA.svsim_auto1.u_big (WA.AUTO1_BIG#0) -> follow: small: 34 statements, as the top-level module' de.raw
grep -q '^SVSIM-AUTO: WA.svsim_auto1 (WA.SVSIM_AUTO1#0) -> follow: small: 9 statements, as the rest of the design' de.raw
grep -q '^SVSIM-AUTO: about 41 statements as written: the elaboration lowered for the RTL islands' de.raw
run d NVC_SVSIM_STATS=1 nvc --work=wa -r svsim_auto1
grep -q '^SVSIM-AUTO: 0 module bodies run in svsim, the others in the RTL islands (chosen when the design was elaborated)' d.raw
! grep -q ' svsim (' d.raw
diff -u o.txt d.txt

# The thresholds apply when the design is elaborated, not when it runs
run d2 NVC_SVSIM_STATS=1 NVC_SV_AUTO_MIN_PROCS=4 nvc --work=wa -r svsim_auto1
! grep -q ' svsim (' d2.raw
diff -u o.txt d2.txt

# Size: u_big runs in svsim (with the top-level module), u_noisy has a
# process with a delay that stays in the kernel, u_wide is mostly ports
run se NVC_SVSIM_STATS=1 NVC_SV_AUTO_MIN_PROCS=4 \
    nvc --work=wa -e --sv-engine=auto svsim_auto1
grep -q '^SVSIM-AUTO: WA.svsim_auto1.u_big (WA.AUTO1_BIG#0) -> svsim: size;' \
  se.raw
grep -q '^SVSIM-AUTO: WA.svsim_auto1.u_noisy (WA.AUTO1_NOISY#0) -> islands: 20.00% of the processes stay in the kernel' se.raw
grep -q '^SVSIM-AUTO: WA.svsim_auto1.u_wide (WA.AUTO1_WIDE#0) -> islands: the ports are 66.67% of the net bits' se.raw
grep -q '^SVSIM-AUTO: WA.svsim_auto1 (WA.SVSIM_AUTO1#0) -> svsim: a subtree below runs in svsim;' se.raw
run s NVC_SVSIM_STATS=1 nvc --work=wa -r svsim_auto1
grep -q '^SVSIM-AUTO: 4 module bodies run in svsim, the others in the RTL islands (chosen when the design was elaborated)' s.raw
grep -q '^SVSIM: WA.AUTO1_BANK#0 svsim (4 cones)$' s.raw
grep -q '^SVSIM: WA.AUTO1_NOISY#0 islands (auto)$' s.raw
grep -q '^SVSIM: WA.AUTO1_WIDE#0 islands (auto)$' s.raw
diff -u o.txt s.txt

# Clock groups: 21 flip-flops behind four gated clocks (7 groups)
run ge NVC_SVSIM_STATS=1 NVC_SV_AUTO_MIN_PROCS=1e6 NVC_SV_AUTO_MIN_FF=8 \
    NVC_SV_AUTO_MIN_GROUPS=0.2 nvc --work=wa -e --sv-engine=auto svsim_auto1
grep -q '^SVSIM-AUTO: WA.svsim_auto1.u_big (WA.AUTO1_BIG#0) -> svsim: clock groups; instances=9 procs=26 eligible=26 ff=21 groups=7 ' ge.raw
grep -q '^SVSIM-AUTO: WA.svsim_auto1.u_wide (WA.AUTO1_WIDE#0) -> islands: below' \
  ge.raw
run g nvc --work=wa -r svsim_auto1
diff -u o.txt g.txt

# Many flip-flops for the number of processes
run fe NVC_SVSIM_STATS=1 NVC_SV_AUTO_MIN_PROCS=1e6 NVC_SV_AUTO_MIN_FF=1e6 \
    NVC_SV_AUTO_MID_PROCS=20 NVC_SV_AUTO_MANY_FF=16 \
    nvc --work=wa -e --sv-engine=auto svsim_auto1
grep -q '^SVSIM-AUTO: WA.svsim_auto1.u_big (WA.AUTO1_BIG#0) -> svsim: flip-flops;' fe.raw
run f nvc --work=wa -r svsim_auto1
diff -u o.txt f.txt

# Wide datapath: u_big has a 256-bit history register; the small u_wide
# follows the top-level module into svsim
run we NVC_SVSIM_STATS=1 NVC_SV_AUTO_MIN_PROCS=60 NVC_SV_AUTO_MIN_FF=1e6 \
    NVC_SV_AUTO_MIN_WIDE=200 NVC_SV_AUTO_WIDE_PER_PROC=8 \
    nvc --work=wa -e --sv-engine=auto svsim_auto1
grep -q '^SVSIM-AUTO: WA.svsim_auto1.u_big (WA.AUTO1_BIG#0) -> svsim: wide datapath;' we.raw
grep -q '^SVSIM-AUTO: WA.svsim_auto1.u_wide (WA.AUTO1_WIDE#0) -> follow: small' \
  we.raw
run w NVC_SVSIM_STATS=1 nvc --work=wa -r svsim_auto1
grep -q '^SVSIM: WA.AUTO1_WIDE#0 svsim (2 cones)$' w.raw
diff -u o.txt w.txt

# --stats prints the choice too
run t nvc --work=wa -r --stats svsim_auto1
grep -q '^SVSIM-AUTO: 6 module bodies run in svsim' t.raw

# Elaboration and run in one command: the elaboration lowers the design
# for the engine guessed from its size (the islands here) and, as some of
# it runs in svsim, the design is lowered again
run c NVC_SVSIM_STATS=1 NVC_SV_AUTO_MIN_PROCS=4 NVC_SV_ENGINE=auto \
    nvc --work=wc -a $src -e svsim_auto1 -r
grep -q '^SVSIM-AUTO: WC.svsim_auto1.u_big (WC.AUTO1_BIG#0) -> svsim: size;' \
  c.raw
grep -q '^SVSIM-AUTO: 4 module bodies that run in svsim were lowered for the RTL islands' c.raw
grep -q '^SVSIM: WC.AUTO1_BANK#0 svsim (4 cones)$' c.raw
diff -u o.txt c.txt

# ... the guess was right: the run uses what the elaboration lowered
run c2 NVC_SVSIM_STATS=1 nvc --work=wc2 -a $src -e --sv-engine=auto \
    svsim_auto1 -r
! grep -q ' svsim (' c2.raw
! grep -q 'lowered for' c2.raw
diff -u o.txt c2.txt

# ... guessed svsim (lowered threshold): wrong for u_noisy and u_wide
run c3 NVC_SVSIM_STATS=1 NVC_SV_AUTO_MIN_PROCS=4 NVC_SV_AUTO_MIN_GUESS=10 \
    nvc --work=wc3 -a $src -e --sv-engine=auto svsim_auto1 -r
grep -q '^SVSIM-AUTO: 2 module bodies that run in the RTL islands were lowered for svsim' c3.raw
grep -q '^SVSIM: WC3.AUTO1_NOISY#0 islands (auto)$' c3.raw
diff -u o.txt c3.txt

# ... guessed svsim and right: every module body runs in svsim
run c4 NVC_SVSIM_STATS=1 NVC_SV_AUTO_MIN_PROCS=4 NVC_SV_AUTO_MIN_GUESS=10 \
    NVC_SV_AUTO_MAX_KERNEL=100 NVC_SV_AUTO_MAX_CUT=100 \
    nvc --work=wc4 -a $src -e --sv-engine=auto svsim_auto1 -r
grep -q '^SVSIM-AUTO: about 41 statements as written: the elaboration lowered for svsim' c4.raw
! grep -q 'lowered for the RTL islands\|were lowered for svsim' c4.raw
! grep -q ' islands (auto)' c4.raw
diff -u o.txt c4.txt

# The engine comes from the library: auto in the run's environment does
# not change a design elaborated for the islands
run i NVC_SVSIM_STATS=1 NVC_SV_ENGINE=auto NVC_SV_AUTO_MIN_PROCS=4 \
    nvc --work=wo -r svsim_auto1
! grep -q '^SVSIM' i.raw

# A bad threshold is an error
! NVC_SV_AUTO_MIN_PROCS=many nvc --work=wa -e --sv-engine=auto \
  svsim_auto1 > bad.txt 2>&1
grep -q "invalid value 'many' for NVC_SV_AUTO_MIN_PROCS" bad.txt
