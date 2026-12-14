// A buf gate on the --sv-engine=core path drives x for a z input
// (IEEE 1800-2017 table 28-5), as not does
module svcore_buf1_dut (input a, output y, output y2);
  buf b0 (y, a);
  not n0 (y2, a);
endmodule
module svcore_buf1;
  reg a; wire y, y2;
  svcore_buf1_dut d (a, y, y2);
  initial begin
    a = 0; #1 $display("%b %b %b", a, y, y2);
    a = 1'bz; #1 $display("%b %b %b", a, y, y2);
    a = 1'bx; #1 $display("%b %b %b", a, y, y2);
    a = 1; #1 $display("%b %b %b", a, y, y2);
  end
endmodule
