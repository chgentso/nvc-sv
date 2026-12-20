// Two timing checks sharing a source signal with delayed copies
module vlog_tcheck_dly_copy1;
  wire clk, din, dclk1, ddin1, dclk2, ddin2, nt, c1, c2;
  assign clk = 1'b0;
  assign din = 1'b1;

  specify
    $setuphold(posedge clk, negedge din, 0:0:0, 0:0:0, nt, c1, c2, dclk1, ddin1);
    $recrem(posedge clk, negedge din, 0:0:0, 0:0:0, nt, c1, c2, dclk2, ddin2);
  endspecify

  initial begin
    if (dclk1 !== 1'b0 || ddin1 !== 1'b1 || dclk2 !== 1'b0 || ddin2 !== 1'b1)
      $fatal(1, "mismatch %b %b %b %b", dclk1, ddin1, dclk2, ddin2);
    $display("PASSED");
  end
endmodule
