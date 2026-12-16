module cnt (input [3:0] inc, output [7:0] o);
  assign o = {4'h0, inc} + 8'd10;
endmodule

module vlog_inst_array_unpacked;
  wire [3:0] inc[3:0];
  wire [7:0] cval1[0:3];
  wire [7:0] cval2[3:0];
  wire [7:0] cval3[3:0];

  assign inc[0] = 0;
  assign inc[1] = 1;
  assign inc[2] = 2;
  assign inc[3] = 3;

  // Both ordered the same way
  cnt u2[3:0] (.inc(inc), .o(cval2));
  // The array is declared in the opposite direction: elements pair from
  // the left
  cnt u1[3:0] (.inc(inc), .o(cval1));
  // A slice of a larger array
  wire [7:0] big[7:0];
  cnt u3[3:0] (.inc(inc), .o(big[7:4]));
  assign cval3[3:0] = big[7:4];

  initial begin
    #1;
    if (cval2[0] !== 10 || cval2[3] !== 13) $fatal(1, "cval2 %0d %0d", cval2[0], cval2[3]);
    if (cval1[0] !== 13 || cval1[3] !== 10) $fatal(1, "cval1 %0d %0d", cval1[0], cval1[3]);
    if (cval3[0] !== 10 || cval3[3] !== 13) $fatal(1, "cval3 %0d %0d", cval3[0], cval3[3]);
    $display("PASSED");
  end
endmodule
