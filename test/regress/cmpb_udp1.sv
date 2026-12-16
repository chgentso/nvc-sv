primitive latch (output reg o = 1'b1, input d, input en);
  table
    // d en : o : o+
    0  1  : ? : 0;
    1  1  : ? : 1;
    ?  0  : ? : -;
  endtable
endprimitive

module cmpb_udp1;
  wire o;
  reg d, en;
  latch u (o, d, en);
  initial begin
    #1 $display("%b", o);
    d = 0; en = 1;
    #1 $display("%b", o);
  end
endmodule
