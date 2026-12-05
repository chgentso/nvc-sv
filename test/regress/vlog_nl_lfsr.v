// Netlist-shaped 8-bit LFSR with a pattern detector state machine.  The
// LFSR seed comes from the INIT values the global reset loads.
`include "nlcells/cells.vh"

module vlog_nl_lfsr;
  reg clk = 0;
  wire [7:0] r;
  wire fb, s0, s1, ns0, ns1, found;
  integer i, nfound = 0;

  always #5 clk = ~clk;

  nl_lut4 #(.INIT(16'h6996)) u_fb (.O(fb), .I0(r[7]), .I1(r[5]), .I2(r[4]), .I3(r[3]));

  nl_dff_sce #(.INIT(1'b1)) u_r0 (.Q(r[0]), .C(clk), .CE(1'b1), .D(fb), .S(1'b0));
  genvar g;
  for (g = 1; g < 8; g = g + 1) begin : sh
    nl_dff_rce u_r (.Q(r[g]), .C(clk), .CE(1'b1), .D(r[g-1]), .R(1'b0));
  end

  // States: 0 idle, 1 one 1 seen, 2 two or more 1s, 3 found (a 0 after them)
  nl_lut4 #(.INIT(16'h9292)) u_ns0 (.O(ns0), .I0(r[0]), .I1(s0), .I2(s1), .I3(1'b0));
  nl_lut4 #(.INIT(16'h3838)) u_ns1 (.O(ns1), .I0(r[0]), .I1(s0), .I2(s1), .I3(1'b0));
  nl_dff_rce u_s0 (.Q(s0), .C(clk), .CE(1'b1), .D(ns0), .R(1'b0));
  nl_dff_rce u_s1 (.Q(s1), .C(clk), .CE(1'b1), .D(ns1), .R(1'b0));
  nl_lut4 #(.INIT(16'h8888)) u_found (.O(found), .I0(s0), .I1(s1), .I2(1'b0), .I3(1'b0));

  initial begin
    #1 $display("t=%0t r=%h s=%b%b found=%b", $time, r, s1, s0, found);
    for (i = 0; i < 40; i = i + 1) begin
      @(posedge clk);
      #1;
      if (found) nfound = nfound + 1;
      $display("t=%0t r=%h s=%b%b found=%b", $time, r, s1, s0, found);
    end
    $display("found %0d times", nfound);
    $finish;
  end
endmodule
