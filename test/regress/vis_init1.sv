// A variable whose initial value reads a net which only a cone of the SV
// engine uses: the net keeps its kernel signal (vis_init1.sh)
module vis_init1_dut (input logic clk, input logic [7:0] d, output logic [7:0] q);
  logic [7:0] mid;
  logic [7:0] snap = mid;
  assign mid = d + 8'd1;
  always_ff @(posedge clk) q <= mid ^ snap;
endmodule
module vis_init1;
  logic clk = 0;
  logic [7:0] d = 8'd5, q;
  vis_init1_dut u(.clk(clk), .d(d), .q(q));
  initial begin #5 clk = 1; #5 clk = 0; #5 $display("q=%h", q); $finish; end
endmodule
