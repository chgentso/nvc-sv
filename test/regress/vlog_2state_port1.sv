// The output port of a variable which no process has assigned yet: x for a
// four-state variable, 0 for a two-state one and with --2state for one only
// RTL processes write
module v2p_sub (input clk, input [3:0] a, output reg [3:0] q,
                output bit [3:0] b);
  always @(posedge clk) q <= a;
  always @(posedge clk) b <= a;
endmodule

module vlog_2state_port1;
  reg clk = 0;
  reg [3:0] a = 5;
  wire [3:0] q, b;
  v2p_sub s(clk, a, q, b);
  initial begin
    #1 $display("q=%b b=%b", q, b);
    clk = 1;
    #1 $display("q=%b b=%b", q, b);
    $finish;
  end
endmodule
