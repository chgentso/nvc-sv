run 100 ns
foreach s {/y /dut/vis_tcl1_vtop/w /dut/vis_tcl1_vtop/u0/t1
           /dut/vis_tcl1_vtop/u1/t2 /dut/vis_tcl1_vtop/nothere} {
   if {[catch {examine $s} e]} { puts "examine $s: $e" } \
   else { puts "examine $s = $e" }
}
if {[catch {force /dut/vis_tcl1_vtop/u0/t2 8'h00} e]} { puts "force: $e" }
if {[catch {noforce /dut/vis_tcl1_vtop/w} e]} { puts "noforce: $e" }
