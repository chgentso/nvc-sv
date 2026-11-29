// A hierarchical force of a variable that an always_comb block assigns
// before it reads it (not in the read set of its cone, and stored without
// a mark, SVSIM_NET_UNMARKED): the block runs again with the forced value
// as with --rtl-islands=off, and after the release keeps it until the
// variable is next assigned

module sf_dut(input logic [7:0] a, output logic [7:0] y);
   logic [7:0] t;
   always_comb begin
      t = a + 8'd1;
      y = t ^ 8'h0f;
   end
endmodule

module svsim_force1;
   logic [7:0] a = 8'd3;
   wire [7:0] y;
   sf_dut u(a, y);
   initial begin
      #10 a = 8'd7;
      #5 force u.t = 8'h55;
      #10 a = 8'd9;
      #10 release u.t;
      #10 a = 8'd11;
   end
   always @(y) $display("%0t y=%b", $time, y);
endmodule
