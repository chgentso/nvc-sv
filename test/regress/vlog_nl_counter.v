// Netlist-shaped 4-bit counter: table cells compute the next state,
// flops with a delayed output hold it.  Bit 3 is stored inverted
// (IS_D_INV) and bit 2 uses a falling-edge flop on an inverted clock.
`include "nlcells/cells.vh"

module vlog_nl_counter;
  reg clk = 0, rst = 1, en = 0;
  wire [3:0] q, d;
  wire q3_n;
  wire clk_n;
  integer i, errors = 0;
  reg [3:0] model_q = 4'd0;

  always @(posedge clk)
    if (rst) model_q <= 4'd8;
    else if (en) model_q <= model_q + 4'd1;

  always #5 clk = ~clk;

  nl_lut2 #(.INIT(4'h1)) u_clkn (.O(clk_n), .I0(clk), .I1(1'b0));

  nl_lut4 #(.INIT(16'h5555)) u_d0 (.O(d[0]), .I0(q[0]), .I1(1'b0), .I2(1'b0), .I3(1'b0));
  nl_lut4 #(.INIT(16'h6666)) u_d1 (.O(d[1]), .I0(q[0]), .I1(q[1]), .I2(1'b0), .I3(1'b0));
  nl_lut4 #(.INIT(16'h7878)) u_d2 (.O(d[2]), .I0(q[0]), .I1(q[1]), .I2(q[2]), .I3(1'b0));
  nl_lut4 #(.INIT(16'h7f80)) u_d3 (.O(d[3]), .I0(q[0]), .I1(q[1]), .I2(q[2]), .I3(q[3]));

  nl_dff_rce u_q0 (.Q(q[0]), .C(clk), .CE(en), .D(d[0]), .R(rst));
  nl_dff_rce u_q1 (.Q(q[1]), .C(clk), .CE(en), .D(d[1]), .R(rst));
  nl_dff_rce #(.IS_C_INV(1'b1)) u_q2 (.Q(q[2]), .C(clk_n), .CE(en), .D(d[2]), .R(rst));
  nl_dff_rce #(.INIT(1'b1), .IS_D_INV(1'b1)) u_q3 (.Q(q3_n), .C(clk), .CE(en), .D(d[3]), .R(rst));
  // The flop stores the inverse of the next bit 3, so its reset value
  // 0 means 1; the counter starts at 8 after the reset
  nl_lut2 #(.INIT(4'h5)) u_q3inv (.O(q[3]), .I0(q3_n), .I1(1'b0));

  initial begin
    #1 $display("t=%0t q=%b (global reset)", $time, q);
    repeat (4) @(posedge clk);
    #1 $display("t=%0t q=%b (reset)", $time, q);
    rst = 0; en = 1;
    for (i = 0; i < 20; i = i + 1) begin
      @(posedge clk);
      #1;
      if (i == 9) en = 0;
      if (i == 12) en = 1;
      $display("t=%0t q=%b", $time, q);
      if (q !== model_q) errors = errors + 1;
    end
    $display("%s", errors == 0 ? "PASSED" : "FAILED");
    $finish;
  end
endmodule
