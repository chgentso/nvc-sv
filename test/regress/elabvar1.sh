set -xe

# Run options that the lowering depends on no longer mean that every run
# lowers the whole design again: the first run with such options keeps its
# lowering next to the one of the elaboration and later runs load it

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_2STATE NVC_ACCESS
unset NVC_ELAB_MIR NVC_ELAB_MIR_VARIANTS NVC_SVSIM_STATS

nvariants () {
  ls work | grep -c 'ELABVAR1\.elab\.mir\.v' || true
}

nvc-sv -a -DINC=3 $TESTDIR/regress/elabvar1.sv -e --sv-engine=core elabvar1
test -f work/WORK.ELABVAR1.elab.mir
test "$(nvariants)" = 0

# As elaborated: the kept lowering is used, nothing is said or written
nvc-sv -r --stats elabvar1 > plain.out 2>&1
grep -q "q=ac" plain.out
grep -q "elab_mir:yes" plain.out
! grep -q "lowered design kept" plain.out
test "$(nvariants)" = 0

# Two-state for the run only: lowered once, then loaded
NVC_2STATE=all nvc-sv -r --stats elabvar1 > v1.out 2>&1
grep -q "q=ac" v1.out
grep -q "two-state mode differs (elaborated with --2state=off, run with --2state=all)" v1.out
grep -q "kept for later runs" v1.out
grep -q "elab_mir:variant" v1.out
test "$(nvariants)" = 1

NVC_2STATE=all nvc-sv -r --stats elabvar1 > v2.out 2>&1
grep -q "q=ac" v2.out
grep -q "elab_mir:variant" v2.out
! grep -q "lowered design kept" v2.out
test "$(nvariants)" = 1

# Nothing is printed without --stats or --verbose
NVC_2STATE=all nvc-sv -r elabvar1 > v3.out 2>&1
! grep -q "lowered design" v3.out

# A waveform dump with the static engine is another variant; what the dump
# selects is part of its identity
nvc-sv -r --stats --wave=w1.fst elabvar1 > w1.out 2>&1
grep -q "signals made visible" w1.out
grep -q "elab_mir:variant" w1.out
test "$(nvariants)" = 2
nvc-sv -r --stats --wave=w2.fst elabvar1 > w2.out 2>&1
! grep -q "lowered design kept" w2.out
grep -q "elab_mir:variant" w2.out
test "$(nvariants)" = 2

# No more than four are kept for a design
for sig in r1 r2 q d clk; do
  nvc-sv -r --stats --wave=w3.fst --exclude="*.u.$sig" elabvar1 > w3.out 2>&1
  grep -q "kept for later runs" w3.out
  grep -q "q=ac" w3.out
done
test "$(nvariants)" = 4

# Turned off: the design is lowered again in every run, as before
NVC_ELAB_MIR_VARIANTS=0 nvc-sv -r --stats --wave=w4.fst --exclude="*.rst" \
    elabvar1 > off.out 2>&1
grep -q "is lowered again in this run" off.out
grep -q "elab_mir:no" off.out
grep -q "q=ac" off.out
test "$(nvariants)" = 4

# A variant is never used for another design: elaborating again removes
# them, and a stale file that comes back is recognised
mkdir -p stale
cp work/WORK.ELABVAR1.elab.mir.v* stale/
nvc-sv -a -DINC=5 $TESTDIR/regress/elabvar1.sv -e --sv-engine=core elabvar1
test "$(nvariants)" = 0
cp stale/* work/
NVC_2STATE=all nvc-sv -r --stats elabvar1 > s1.out 2>&1
grep -q "q=ae" s1.out
grep -q "kept for later runs" s1.out
nvc-sv -r --stats --wave=w5.fst --exclude="*.u.r1" elabvar1 > s2.out 2>&1
grep -q "q=ae" s2.out
grep -q "kept for later runs" s2.out
nvc-sv -r --stats elabvar1 > s3.out 2>&1
grep -q "q=ae" s3.out
grep -q "elab_mir:yes" s3.out
