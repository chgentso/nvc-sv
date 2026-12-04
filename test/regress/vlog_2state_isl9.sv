// --2state=islands with a generate block, elaborated and run separately:
// the processes of the generate block are two-state in every engine
module v2i9_sub #(parameter N = 2) (input clk, input [N-1:0] a,
                                    output [N-1:0] q);
  for (genvar i = 0; i < N; i++) begin : g
    localparam int K = i;
    reg r;
    always @(posedge clk) r <= a[K];
    assign q[i] = r;
  end
endmodule

module vlog_2state_isl9;
  reg clk = 0;
  reg [1:0] a = 2'b10;
  wire [1:0] q;
  v2i9_sub s(clk, a, q);
  initial begin
    #1 $display("q=%b", q);
    clk = 1;
    #1 $display("q=%b", q);
    $finish;
  end
endmodule
