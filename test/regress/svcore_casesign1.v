`timescale 1ns/1ns
// A case selector is evaluated at its own self-determined width and sign and
// extended to the common width only afterwards (IEEE 1800 12.5): the one bit
// signed s is -1 in s - 4'sb0001 whatever the sign of the case items.
module svcore_casesign1_dut(input clk, input rst);
  reg [5:0] r;
  reg signed [0:0] s;
  reg signed [7:0] a, b;
  reg [7:0] c;
  always @(posedge clk) if (rst) r <= 6'b010001;
  always @* s = r[0];
  always @* begin
    a = 1;
    case (s - 4'sb0001)
      4'b1110: a = 7;
    endcase
  end
  always @* begin
    b = 1;
    case (s - 4'sb0001)
      4'sb1110: b = 7;
    endcase
  end
  always @* begin
    c = 1;
    case (s)
      8'hff: c = 9;
      4'b1111: c = 5;
    endcase
  end
  // observers keep the block in the svcore region
  always @(a) $display("A %0d %0d", $time, a);
  always @(b) $display("B %0d %0d", $time, b);
  always @(c) $display("C %0d %0d", $time, c);
endmodule

module svcore_casesign1;
  reg clk = 0;
  reg rst = 0;
  svcore_casesign1_dut dut (clk, rst);
  initial begin #1 clk = 0; #4 clk = 1; forever #5 clk = ~clk; end
  initial begin #2 rst = 1; end
  initial #20 $finish;
endmodule
