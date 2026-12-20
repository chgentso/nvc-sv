module vlog_force_port_var_leaf(input [3:0] a, output [3:0] y);
  assign y = a;
endmodule

module vlog_force_port_var1;
  reg [3:0] r;
  wire [3:0] y;

  vlog_force_port_var_leaf u(.a(r), .y(y));

  initial begin
    r = 4'b0101; #1;
    if (y !== 4'b0101) $fatal(1, "FAIL init %b", y);

    force u.a = 4'b1010; #1;
    if (y !== 4'b1010 || r !== 4'b0101)
      $fatal(1, "FAIL force y=%b r=%b", y, r);

    release u.a; #1;
    if (y !== 4'b0101 || r !== 4'b0101)
      $fatal(1, "FAIL release y=%b r=%b", y, r);

    $display("PASSED");
  end
endmodule
