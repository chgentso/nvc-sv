// With --2state=all a net starts at 0, so the value a continuous assignment
// or an always_comb block gives it at time zero is a rising edge when it is
// 1 and no edge when it is 0 (there is no change from x).  The RTL islands,
// svsim and the kernel agree.

module vlog_2state_t0edge1;
   logic z_comb, z_asg, o_comb, o_asg;
   logic [7:0] nz_comb = 0, nz_asg = 0, no_comb = 0, no_asg = 0;
   logic [7:0] pz_comb = 0, pz_asg = 0, po_comb = 0, po_asg = 0;

   always_comb z_comb = 1'b0;
   assign z_asg = 1'b0;
   always_comb o_comb = 1'b1;
   assign o_asg = 1'b1;

   always_ff @(negedge z_comb) nz_comb <= nz_comb + 1;
   always_ff @(negedge z_asg) nz_asg <= nz_asg + 1;
   always_ff @(negedge o_comb) no_comb <= no_comb + 1;
   always_ff @(negedge o_asg) no_asg <= no_asg + 1;
   always_ff @(posedge z_comb) pz_comb <= pz_comb + 1;
   always_ff @(posedge z_asg) pz_asg <= pz_asg + 1;
   always_ff @(posedge o_comb) po_comb <= po_comb + 1;
   always_ff @(posedge o_asg) po_asg <= po_asg + 1;

   initial #1 $display("neg %0d %0d %0d %0d pos %0d %0d %0d %0d",
                       nz_comb, nz_asg, no_comb, no_asg,
                       pz_comb, pz_asg, po_comb, po_asg);
endmodule
