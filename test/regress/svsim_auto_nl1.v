// --sv-engine=auto sends a netlist of small leaf cells to svsim
`include "nlcells/cells.vh"

module svsim_auto_nl1_dut (input clk, rst, en, output [3:0] q);
  wire [3:0] d;
  nl_lut4 #(.INIT(16'h5555)) u_d0 (.O(d[0]), .I0(q[0]), .I1(1'b0), .I2(1'b0), .I3(1'b0));
  nl_lut4 #(.INIT(16'h6666)) u_d1 (.O(d[1]), .I0(q[0]), .I1(q[1]), .I2(1'b0), .I3(1'b0));
  nl_lut4 #(.INIT(16'h7878)) u_d2 (.O(d[2]), .I0(q[0]), .I1(q[1]), .I2(q[2]), .I3(1'b0));
  nl_lut4 #(.INIT(16'h7f80)) u_d3 (.O(d[3]), .I0(q[0]), .I1(q[1]), .I2(q[2]), .I3(q[3]));
  nl_dff_rce u_q0 (.Q(q[0]), .C(clk), .CE(en), .D(d[0]), .R(rst));
  nl_dff_rce u_q1 (.Q(q[1]), .C(clk), .CE(en), .D(d[1]), .R(rst));
  nl_dff_rce u_q2 (.Q(q[2]), .C(clk), .CE(en), .D(d[2]), .R(rst));
  nl_dff_rce u_q3 (.Q(q[3]), .C(clk), .CE(en), .D(d[3]), .R(rst));
endmodule

module svsim_auto_nl1;
  reg clk = 0, rst = 1, en = 0;
  wire [3:0] q;
  integer i;

  svsim_auto_nl1_dut dut (.clk(clk), .rst(rst), .en(en), .q(q));

  always #5 clk = ~clk;

  initial begin
    repeat (4) @(posedge clk);
    #1 $display("t=%0t q=%b", $time, q);
    rst = 0; en = 1;
    for (i = 0; i < 20; i = i + 1) begin
      @(posedge clk);
      #1 $display("t=%0t q=%b", $time, q);
    end
    $finish;
  end
endmodule
