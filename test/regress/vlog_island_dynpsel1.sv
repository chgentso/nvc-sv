// A dynamic indexed part-select store of an RTL island signal that is
// only partly inside the vector writes the bits inside it and no others
// (IEEE 1800-2017 11.5.1: bits outside the declared range are not written)
module dynpsel_comb(input logic [7:0] lo, input logic [5:0] idx,
                    input logic [26:0] v, output logic [24:0] s);
  always_comb begin
    s = {17'b0, lo};
    s[idx +: 19] = v[18:0];
  end
endmodule

module vlog_island_dynpsel1;
  logic [7:0] lo = 8'hff;
  logic [5:0] idx;
  logic [26:0] v = 27'h7;
  wire [24:0] s;
  dynpsel_comb u(.lo, .idx, .v, .s);

  task check(logic [24:0] exp);
    if (s !== exp)
      $fatal(1, "idx=%0d s=%b expected %b", idx, s, exp);
  endtask

  initial begin
    idx = 5;  #1 check(25'b0000000000000000011111111);  // Inside: 7 at bit 5
    idx = 20; #1 check(25'b0011100000000000011111111);  // Bits 20..24 only
    idx = 24; #1 check(25'b1000000000000000011111111);  // Bit 24 only
    idx = 30; #1 check(25'b0000000000000000011111111);  // Outside
    v = 27'h7ffff; idx = 0; #1 check(25'b0000001111111111111111111);
    $display("PASSED");
  end
endmodule
