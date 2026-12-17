// An always_comb block is sensitive to what the initial value of an
// automatic variable declared in it reads (IEEE 1800-2017 9.2.2.2.1)
module vlog_combinit1_dut(input logic [3:0] k, output logic [3:0] o1, o2);
  logic [3:0] a [2];
  assign a[0] = 4'b0011;
  assign a[1] = k;
  always_comb begin
    automatic logic [3:0] t = k;
    o1 = t;
  end
  always_comb begin
    automatic logic [3:0] u [2] = a;
    o2 = u[1];
  end
endmodule

module vlog_combinit1;
  logic [3:0] k = 4'b1100;
  wire [3:0] o1, o2;
  vlog_combinit1_dut d(.*);
  initial begin
    #1 $display("k=%b: %b %b", k, o1, o2);
    k = 4'b0101;
    #1 $display("k=%b: %b %b", k, o1, o2);
    k = 4'b1001;
    #1 $display("k=%b: %b %b", k, o1, o2);
  end
endmodule
