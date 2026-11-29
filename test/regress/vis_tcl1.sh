set -xe

# Tcl examine, force and noforce of Verilog signals that --access=auto
# hides give the "not visible" error of VPI, whether or not the signal has
# a kernel signal (vis_tcl1.vhd, vis_tcl1.sv, vis_tcl1.tcl)

unset NVC_ACCESS NVC_SV_ENGINE

nvc -a $TESTDIR/regress/vis_tcl1.sv -a $TESTDIR/regress/vis_tcl1.vhd \
    -e vis_tcl1
nvc --work=wf -a $TESTDIR/regress/vis_tcl1.sv \
    -a $TESTDIR/regress/vis_tcl1.vhd -e --sv-engine=fast vis_tcl1

cat > expect.txt <<EOT
examine /y = "00001000"
examine /dut/vis_tcl1_vtop/w: signal vis_tcl1.dut.vis_tcl1_vtop.w is not visible; rerun with --access=r:vis_tcl1.dut.vis_tcl1_vtop.* (or --access=full)
examine /dut/vis_tcl1_vtop/u0/t1: signal vis_tcl1.dut.vis_tcl1_vtop.u0.t1 is not visible; rerun with --access=r:vis_tcl1.dut.vis_tcl1_vtop.u0.* (or --access=full)
examine /dut/vis_tcl1_vtop/u1/t2: signal vis_tcl1.dut.vis_tcl1_vtop.u1.t2 is not visible; rerun with --access=r:vis_tcl1.dut.vis_tcl1_vtop.u1.* (or --access=full)
examine /dut/vis_tcl1_vtop/nothere: cannot find name '/dut/vis_tcl1_vtop/nothere'
force: signal vis_tcl1.dut.vis_tcl1_vtop.u0.t2 is not visible; rerun with --access=rw:vis_tcl1.dut.vis_tcl1_vtop.u0.* (or --access=full)
noforce: signal vis_tcl1.dut.vis_tcl1_vtop.w is not visible; rerun with --access=rw:vis_tcl1.dut.vis_tcl1_vtop.* (or --access=full)
EOT

# --do makes every signal visible unless the visibility is given
NVC_ACCESS=auto nvc --do vis_tcl1 $TESTDIR/regress/vis_tcl1.tcl > i.txt 2>&1
NVC_ACCESS=auto nvc --work=wf --do vis_tcl1 $TESTDIR/regress/vis_tcl1.tcl \
    > f.txt 2>&1
for f in i.txt f.txt; do
   grep -E '^(examine|force|noforce)' $f > $f.out
   diff -u expect.txt $f.out
done
