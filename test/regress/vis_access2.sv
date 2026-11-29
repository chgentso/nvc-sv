// Observers that depend on the scope: a bound checker reads the nets
// connected to its ports in the target module, and $dumpvars with scope
// arguments reads only the signals of those scopes (see vis_access2.sh)

`timescale 1ns/1ns
module vis_access2_leaf (input logic clk, input logic [7:0] a,
                         output logic [7:0] q);
   logic [7:0] t;
   assign t = a + 8'd1;
   always_ff @(posedge clk) q <= t;
endmodule
module vis_access2_chk (input logic clk, input logic [7:0] v);
   always @(posedge clk) if (v === 8'hxx) $display("v unknown");
endmodule
module vis_access2_mid (input logic clk, input logic [7:0] a,
                        output logic [7:0] y);
   logic [7:0] w, u;
   vis_access2_leaf u0 (.clk, .a(a), .q(w));
   vis_access2_leaf u1 (.clk, .a(w), .q(y));
   assign u = w ^ 8'h3c;
endmodule
bind vis_access2_mid vis_access2_chk c0 (.clk(clk), .v(u));
module vis_access2;
   logic clk = 0;
   logic [7:0] din = 0, dout;
   vis_access2_mid dut (.clk, .a(din), .y(dout));
   always #5 clk = ~clk;
   initial begin
      $dumpvars(1, vis_access2.dut.u0);
      #40 din = 3;
      #40 $display("dout=%0d", dout);
      $finish;
   end
endmodule
