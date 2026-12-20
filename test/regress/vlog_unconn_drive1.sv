// Test `unconnected_drive pull0/pull1 and `nounconnected_drive
`unconnected_drive pull0
module vlog_unconn_p0(input i, output wire o);
  assign o = i;
endmodule

`unconnected_drive pull1
module vlog_unconn_p1(input i, output wire o);
  assign o = i;
endmodule

`nounconnected_drive
module vlog_unconn_none(input i, output wire o);
  assign o = i;
endmodule

module vlog_unconn_drive1;
  wire o0, o1, on;
  vlog_unconn_p0 u0(.o(o0));
  vlog_unconn_p1 u1(.o(o1));
  vlog_unconn_none un(.o(on));
  initial begin
    #1;
    if (o0 !== 1'b0) $fatal(1, "pull0=%b", o0);
    if (o1 !== 1'b1) $fatal(1, "pull1=%b", o1);
    if (on !== 1'bz) $fatal(1, "none=%b", on);
    $display("PASSED");
  end
endmodule
