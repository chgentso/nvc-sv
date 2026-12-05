// Netlist-shaped 8-bit adder: two-input tables give the propagate bits,
// two chained carry cells the sum, flops register it.
`include "nlcells/cells.vh"

module vlog_nl_adder;
  reg clk = 0;
  reg [7:0] a = 0, b = 0;
  wire [7:0] p, s, sum;
  wire [7:0] co;
  wire cout;
  integer i, errors = 0;
  reg [31:0] seed = 32'h1;
  reg [8:0] want;

  always #5 clk = ~clk;

  genvar g;
  for (g = 0; g < 8; g = g + 1) begin : bit_
    nl_lut2 #(.INIT(4'h6)) u_p (.O(p[g]), .I0(a[g]), .I1(b[g]));
    nl_dff_rce u_q (.Q(sum[g]), .C(clk), .CE(1'b1), .D(s[g]), .R(1'b0));
  end

  nl_carry4 u_c0 (.CO(co[3:0]), .O(s[3:0]), .CI(1'b0), .DI(a[3:0]), .S(p[3:0]));
  nl_carry4 u_c1 (.CO(co[7:4]), .O(s[7:4]), .CI(co[3]), .DI(a[7:4]), .S(p[7:4]));
  nl_dff_rce u_co (.Q(cout), .C(clk), .CE(1'b1), .D(co[7]), .R(1'b0));

  initial begin
    #1 $display("t=%0t sum=%b cout=%b (global reset)", $time, sum, cout);
    repeat (3) @(negedge clk);   // past the global reset
    for (i = 0; i < 24; i = i + 1) begin
      seed = seed * 1103515245 + 12345;
      a = seed[23:16];
      b = seed[31:24];
      if (i == 3) begin a = 8'hff; b = 8'h01; end
      if (i == 4) begin a = 8'h80; b = 8'h80; end
      want = a + b;
      @(posedge clk);
      #1;
      $display("%h + %h = %h%h", a, b, cout, sum);
      if ({cout, sum} !== want) errors = errors + 1;
      @(negedge clk);
    end
    $display("%s", errors == 0 ? "PASSED" : "FAILED");
    $finish;
  end
endmodule
