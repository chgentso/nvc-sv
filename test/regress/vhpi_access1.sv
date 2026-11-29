// Verilog part of vhpi_access1: nets that --access=auto hides

module vhpi_access1_leaf (input logic clk, input logic [7:0] a,
                          output logic [7:0] q);
   logic [7:0] t1;
   assign t1 = a + 8'd1;
   always_ff @(posedge clk) q <= t1;
endmodule

module vhpi_access1_vtop (input logic clk, output logic [7:0] y);
   logic [7:0] w, cnt = 0;
   always_ff @(posedge clk) cnt <= cnt + 1;
   vhpi_access1_leaf u0 (.clk, .a(cnt), .q(w));
   vhpi_access1_leaf u1 (.clk, .a(w), .q(y));
   initial #95 $display("cnt=%0d", cnt);
endmodule
