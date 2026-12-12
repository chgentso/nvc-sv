`timescale 1ps/1ps
module mixed_vec_port_strength_c(inout wire [1:0] p, inout wire s);
  initial begin
    #10;
    if ($sformatf("%v%v %v", p[1], p[0], s) == "We1We0 We1")
      $display("PASSED");
    else
      $display("FAIL: p1=%v p0=%v s=%v", p[1], p[0], s);
  end
endmodule
