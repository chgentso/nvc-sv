module compat0321_m2;
  wire y;
  compat0321_m2_ent #(.W(0)) u (.x(), .z(), .y(y));
  initial begin
    #1;
    if (y !== 1'b1) $fatal(1, "y=%b", y);
    $display("PASSED");
    $finish;
  end
endmodule
