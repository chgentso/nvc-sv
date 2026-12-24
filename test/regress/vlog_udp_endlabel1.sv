// Verify optional ': udp_identifier' label after endprimitive
// (IEEE 1800-2017 29.3.1 / A.5.1).

primitive my_inv (output y, input a);
  table
    0 : 1 ;
    1 : 0 ;
  endtable
endprimitive : my_inv

module vlog_udp_endlabel1;
  logic a = 1'b0;
  wire  y;

  my_inv u0 (y, a);

  initial begin
    #1;
    if (y !== 1'b1)
      $fatal(1, "expected 1, got %b", y);
    a = 1'b1;
    #1;
    if (y !== 1'b0)
      $fatal(1, "expected 0, got %b", y);
    $display("PASSED");
  end
endmodule
