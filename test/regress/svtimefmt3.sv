module svtimefmt3;
  timeunit 1ns; timeprecision 1ps;
  string r;
  initial begin
    #5;
    $timeformat(-9, 2, " ns", -1000);
    $sformat(r, "%t", $time);
    if (r != "5.00 ns") $fatal(1, "FAIL [%s]", r);
    else $display("PASSED");
  end
endmodule
