// Verilog part of vis_tcl1: nets that --access=auto hides from the Tcl
// shell (see vis_tcl1.sh)

module vis_tcl1_leaf (input logic clk, input logic [7:0] a,
                      output logic [7:0] q);
   logic [7:0] t1, t2;
   assign t1 = a + 8'd1;
   always_comb t2 = t1 ^ 8'h0f;
   always_ff @(posedge clk) q <= t2;
endmodule

module vis_tcl1_vtop (input logic clk, output logic [7:0] y);
   logic [7:0] w, cnt = 0;
   always_ff @(posedge clk) cnt <= cnt + 1;
   vis_tcl1_leaf u0 (.clk, .a(cnt), .q(w));
   vis_tcl1_leaf u1 (.clk, .a(w), .q(y));
endmodule
