// A two-state variable starts at zero: driving it with zero when the
// simulation starts is not a value change so it has no event, whereas
// driving it with another value is (IEEE 1800-2023 4.3, 9.4.2)
module vlog_initev2_sub (input bit [3:0] i, output logic [3:0] y);
  always @* y = i | 4'b0101;
  always @(i) $display("%m event %b", i);
endmodule

module vlog_initev2_lsub (input var logic [3:0] i);
  always @(i) $display("%m event %b", i);
endmodule

module vlog_initev2;
  logic [3:0] a;        // x, never assigned
  bit [3:0] b;          // 0, never assigned
  bit [3:0] c, d;
  int k;
  wire [3:0] y1, y2, y3, y4;
  assign c = 4'd6;
  assign d = 4'd0;
  always @(c) $display("c event %b", c);
  always @(d) $display("d event %b", d);
  vlog_initev2_sub u1 (.i(a), .y(y1));
  vlog_initev2_sub u2 (.i(b), .y(y2));
  vlog_initev2_sub u3 (.i(4'd5), .y(y3));
  vlog_initev2_sub u4 (.i(c), .y(y4));
  vlog_initev2_lsub u5 (.i(4'b0000));
  vlog_initev2_lsub u6 (.i(a));
  initial begin
    #1 $display("%b %b %b %b", y1, y2, y3, y4);
    b = 4'd2;
    #1 $display("%b %b %b %b", y1, y2, y3, y4);
    $finish;
  end
endmodule
