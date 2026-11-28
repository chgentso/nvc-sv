// The operands of ?: in an unsigned expression are extended as unsigned
// even when both are signed (IEEE 1800-2023 11.8.2)
module vlog_condsign1;
  logic [7:0] r1 = 8'h80;
  logic signed [11:0] r0 = 12'sh000;
  logic [3:0] s3 = 4'd0;
  logic c = 1'b1;
  logic [15:0] a, b, d, e;
  logic signed [15:0] f;
  assign a = (c ? signed'(r1) : r0) - s3;      // unsigned: zero extended
  assign b = signed'(r1) - s3;
  assign d = (c ? signed'(r1) : r0);           // signed: sign extended
  assign e = (c ? signed'(r1) : r0) + 4'sd0;   // signed
  assign f = (c ? signed'(r1) : r0) | 8'h0;    // unsigned
  initial begin
    #1 $display("%h %h %h %h %h", a, b, d, e, f);
    $display("%h", (c ? signed'(r1) : r0) + 16'd0);
    $display("%h", (c ? signed'(r1) : r0) + 16'sd0);
    $finish;
  end
endmodule
