`timescale 1ns/1ps

module vlog_fmt_wideTime1;
  reg [99:0] v = 100'd1234567890123456789012345;
  reg [99:0] x = 100'bx;
  initial begin
    $display("[%t]", v);
    $timeformat(-9, 0, " ns", 0);
    $display("[%t] [%0t]", v, v);
    $timeformat(-12, 3, " ps", 0);
    $display("[%t]", v);
    $timeformat(-6, 2, " us", 0);
    $display("[%t]", v);
    $timeformat(-9, 0, "", 0);
    $display("[%030t] [%30t] [%-30t]", v, v, v);
    $display("[%t]", x);
    $display("[%t]", -100'sd12345);
  end
endmodule
