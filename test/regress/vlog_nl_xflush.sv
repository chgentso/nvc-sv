// Table cells in a chain between flops, with an unknown input that comes
// and goes: the tables see the X, fall back to the general evaluation and
// read the values of their neighbours, which the fast evaluators keep apart
// from the signals until such a read
`include "nlcells/cells.vh"

module vlog_nl_xflush;
  reg clk = 0;
  reg a = 0, b = 0;
  wire [5:0] w;
  wire [1:0] q;
  integer i;

  always #5 clk = ~clk;

  nl_lut2 #(.INIT(4'h6)) u0 (.O(w[0]), .I0(a), .I1(b));
  nl_lut2 #(.INIT(4'h8)) u1 (.O(w[1]), .I0(w[0]), .I1(q[0]));
  nl_lut2 #(.INIT(4'he)) u2 (.O(w[2]), .I0(w[1]), .I1(a));
  nl_lut2 #(.INIT(4'h6)) u3 (.O(w[3]), .I0(w[2]), .I1(w[0]));
  nl_lut2 #(.INIT(4'h9)) u4 (.O(w[4]), .I0(w[3]), .I1(q[1]));
  nl_lut2 #(.INIT(4'h7)) u5 (.O(w[5]), .I0(w[4]), .I1(w[2]));
  nl_dff_rce u_q0 (.Q(q[0]), .C(clk), .CE(1'b1), .D(w[3]), .R(1'b0));
  nl_dff_rce u_q1 (.Q(q[1]), .C(clk), .CE(1'b1), .D(w[5]), .R(1'b0));

  initial begin
    repeat (4) @(negedge clk);   // past the global reset
    for (i = 0; i < 40; i = i + 1) begin
      a = (i * 5 + i / 3) % 2;
      b = (i * 3 + 1) % 2;
      if (i % 7 == 3) a = 1'bx;
      if (i % 11 == 5) b = 1'bx;
      @(posedge clk);
      #1 $display("%0d: a=%b b=%b q=%b", i, a, b, q);
      @(negedge clk);
    end
    $finish;
  end
endmodule
