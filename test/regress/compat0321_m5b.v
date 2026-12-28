module compat0321_m5b_vchild #(parameter TEST_EN = 1'b0) (output y);
  assign y = TEST_EN & ($bits(TEST_EN) == 1);
endmodule

module compat0321_m5b;
  wire y1, y0, w1, w0;
  compat0321_m5b_ent #(.DATA_WIDTH(8), .TEST_EN(1'b1)) u1 (.y(y1));
  compat0321_m5b_ent #(.DATA_WIDTH(8), .TEST_EN(1'b0)) u0 (.y(y0));
  compat0321_m5b_wrap #(.TEST_EN(1'b1)) uw1 (.y(w1));
  compat0321_m5b_wrap #(.TEST_EN(1'b0)) uw0 (.y(w0));
  initial begin
    #1;
    if (y1 !== 1'b1 || y0 !== 1'b0 || w1 !== 1'b1 || w0 !== 1'b0)
      $fatal(1, "y1=%b y0=%b w1=%b w0=%b", y1, y0, w1, w0);
    $display("PASSED");
    $finish;
  end
endmodule
