(* my_attr = "leading" *)

`timescale 1ps/1ps

module vlog_timescale_attr1_sub;
  int unit_val, prec_val;

  initial begin
    unit_val = $timeunit;
    prec_val = $timeprecision;
  end
endmodule

(* attr_before = "a" *)
`timescale 10ns/1ns
(* attr_after = "b" *)
module vlog_timescale_attr1;
  vlog_timescale_attr1_sub u_sub();

  initial begin
    #1;
    if (u_sub.unit_val !== -12 || u_sub.prec_val !== -12) begin
      $display("FAILED: sub timescale %0d/%0d", u_sub.unit_val, u_sub.prec_val);
      $finish;
    end
    if ($timeunit !== -8 || $timeprecision !== -9) begin
      $display("FAILED: top timescale %0d/%0d", $timeunit, $timeprecision);
      $finish;
    end
    $display("PASSED");
  end
endmodule
