// A conditional expression of unpacked arrays of an integral type in
// continuous, combinational and clocked logic (IEEE 1800-2017 11.4.11):
// with an x condition an element which differs is x.
module vlog_condarray2_dut(input logic clk, input logic c,
                           input logic [3:0] k,
                           output logic [3:0] o0, o1, q0, q1,
                           output logic e, f);
  logic [3:0] a [2], b [2], r [2], q [2];
  assign a[0] = 4'b1010;
  assign a[1] = k;
  assign b[0] = 4'b1010;
  assign b[1] = 4'b0110;
  always_comb r = c ? a : b;
  always_ff @(posedge clk) q <= c ? b : a;
  assign o0 = r[0];
  assign o1 = r[1];
  assign q0 = q[0];
  assign q1 = q[1];
  assign e = (c ? a : b) == a;
  assign f = (c ? a : a) == a;
endmodule

module vlog_condarray2;
  logic clk = 0, c;
  logic [3:0] k = 4'b1100;
  wire [3:0] o0, o1, q0, q1;
  wire e, f;
  vlog_condarray2_dut d(.*);
  initial begin
    c = 1;
    #1 clk = 1; #1 clk = 0;
    #1 $display("c=%b: %b %b %b %b %b %b", c, o0, o1, q0, q1, e, f);
    c = 0;
    #1 clk = 1; #1 clk = 0;
    #1 $display("c=%b: %b %b %b %b %b %b", c, o0, o1, q0, q1, e, f);
    c = 1'bx;
    #1 clk = 1; #1 clk = 0;
    #1 $display("c=%b: %b %b %b %b %b %b", c, o0, o1, q0, q1, e, f);
    k = 4'b0110;
    #1 clk = 1; #1 clk = 0;
    #1 $display("c=%b: %b %b %b %b %b %b", c, o0, o1, q0, q1, e, f);
  end
endmodule
