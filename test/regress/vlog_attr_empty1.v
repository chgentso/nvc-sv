// An attribute with an empty string as its value, as the netlists written
// by synthesis tools carry on their modules and nets
(* note = "" *)
module vlog_attr_empty1;
  (* keep = "", mark = "x" *) wire w;
  (* empty = "" *) reg r = 1'b1;
  (* one = 1 *) reg q = 1'b0;

  assign w = r & ~q;

  initial begin
    #1 $display("w=%b", w);
    if (w === 1'b1) $display("PASSED");
    $finish;
  end
endmodule
