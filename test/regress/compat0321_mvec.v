module compat0321_mvec_top;
  wire [15:0] ya;
  wire [7:0] yb, yc;
  compat0321_mvec #(
    .A("0001000000000000"),
    .B("1110_0100"),
    .C(8'h3c)
  ) u (.ya(ya), .yb(yb), .yc(yc));
  initial begin
    #1;
    if (ya !== 16'h1000 || yb !== 8'he4 || yc !== 8'h3c)
      $fatal(1, "ya=%h yb=%h yc=%h", ya, yb, yc);
    $display("PASSED");
    $finish;
  end
endmodule
