// A level-watched variable backed by a packed 2-state kernel signal
// (SIG_F_PACKED2, either a logic under --2state=all or a bit in 4-state mode)
// starts at 0, not x.  An absorbed always_comb or continuous assignment
// driving 1'b0 at time zero must not produce a falling edge, and driving 1'b1
// must produce a rising edge only.

module watch_edge_dut (
   output logic [3:0] nz_lcomb, nz_lasg, pz_lcomb, pz_lasg,
   output logic [3:0] no_lcomb, no_lasg, po_lcomb, po_lasg,
   output logic [3:0] nz_bcomb, nz_basg, pz_bcomb, pz_basg,
   output logic [3:0] no_bcomb, no_basg, po_bcomb, po_basg
);
   logic lz_comb, lz_asg, lo_comb, lo_asg;
   bit   bz_comb, bz_asg, bo_comb, bo_asg;

   always_comb lz_comb = 1'b0;
   assign      lz_asg  = 1'b0;
   always_comb lo_comb = 1'b1;
   assign      lo_asg  = 1'b1;

   always_comb bz_comb = 1'b0;
   assign      bz_asg  = 1'b0;
   always_comb bo_comb = 1'b1;
   assign      bo_asg  = 1'b1;

   // Ejected level-sensitive watchers force kernel signals (packed 2-state)
   always @(lz_comb) $display("W lz_comb %b", lz_comb);
   always @(lz_asg)  $display("W lz_asg %b",  lz_asg);
   always @(lo_comb) $display("W lo_comb %b", lo_comb);
   always @(lo_asg)  $display("W lo_asg %b",  lo_asg);
   always @(bz_comb) $display("W bz_comb %b", bz_comb);
   always @(bz_asg)  $display("W bz_asg %b",  bz_asg);
   always @(bo_comb) $display("W bo_comb %b", bo_comb);
   always @(bo_asg)  $display("W bo_asg %b",  bo_asg);

   initial begin
      nz_lcomb = 0; nz_lasg = 0; pz_lcomb = 0; pz_lasg = 0;
      no_lcomb = 0; no_lasg = 0; po_lcomb = 0; po_lasg = 0;
      nz_bcomb = 0; nz_basg = 0; pz_bcomb = 0; pz_basg = 0;
      no_bcomb = 0; no_basg = 0; po_bcomb = 0; po_basg = 0;
   end

   always_ff @(negedge lz_comb) nz_lcomb <= nz_lcomb + 4'd1;
   always_ff @(negedge lz_asg)  nz_lasg  <= nz_lasg  + 4'd1;
   always_ff @(posedge lz_comb) pz_lcomb <= pz_lcomb + 4'd1;
   always_ff @(posedge lz_asg)  pz_lasg  <= pz_lasg  + 4'd1;
   always_ff @(negedge lo_comb) no_lcomb <= no_lcomb + 4'd1;
   always_ff @(negedge lo_asg)  no_lasg  <= no_lasg  + 4'd1;
   always_ff @(posedge lo_comb) po_lcomb <= po_lcomb + 4'd1;
   always_ff @(posedge lo_asg)  po_lasg  <= po_lasg  + 4'd1;

   always_ff @(negedge bz_comb) nz_bcomb <= nz_bcomb + 4'd1;
   always_ff @(negedge bz_asg)  nz_basg  <= nz_basg  + 4'd1;
   always_ff @(posedge bz_comb) pz_bcomb <= pz_bcomb + 4'd1;
   always_ff @(posedge bz_asg)  pz_basg  <= pz_basg  + 4'd1;
   always_ff @(negedge bo_comb) no_bcomb <= no_bcomb + 4'd1;
   always_ff @(negedge bo_asg)  no_basg  <= no_basg  + 4'd1;
   always_ff @(posedge bo_comb) po_bcomb <= po_bcomb + 4'd1;
   always_ff @(posedge bo_asg)  po_basg  <= po_basg  + 4'd1;
endmodule

module svsim_2state_watch_edge1;
   logic [3:0] nz_lcomb, nz_lasg, pz_lcomb, pz_lasg;
   logic [3:0] no_lcomb, no_lasg, po_lcomb, po_lasg;
   logic [3:0] nz_bcomb, nz_basg, pz_bcomb, pz_basg;
   logic [3:0] no_bcomb, no_basg, po_bcomb, po_basg;

   watch_edge_dut uut (.*);

   initial begin
      #1;
      $display("LOGIC neg=%0d,%0d,%0d,%0d pos=%0d,%0d,%0d,%0d",
               nz_lcomb, nz_lasg, no_lcomb, no_lasg,
               pz_lcomb, pz_lasg, po_lcomb, po_lasg);
      $display("BIT   neg=%0d,%0d,%0d,%0d pos=%0d,%0d,%0d,%0d",
               nz_bcomb, nz_basg, no_bcomb, no_basg,
               pz_bcomb, pz_basg, po_bcomb, po_basg);
      $finish;
   end
endmodule
