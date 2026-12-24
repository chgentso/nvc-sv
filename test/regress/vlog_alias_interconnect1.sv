// Verify net alias statements on interconnect nets (IEEE 1800-2017 6.6.8 / 10.11).

module vlog_alias_interconnect1;
  interconnect a, b, c;
  interconnect [3:0] d, e;

  alias a = b = c;
  alias d = e;

  initial begin
    #1;
    $display("PASSED");
  end
endmodule
